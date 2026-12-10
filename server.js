import { createHash, randomUUID } from 'node:crypto';
import { EventEmitter } from 'node:events';
import { readFileSync, renameSync, watchFile } from 'node:fs';
import { rename, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { networkInterfaces } from 'node:os';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { ReadlineParser, SerialPort } from 'serialport';

const DISTANCE_HISTORY_MS = 30000;
const AUTO_SAMPLE_WINDOW_MS = 750;
const AUTO_ECHO_TIMEOUT_MS = 750;
const AUTO_RECOVERY_SPREAD_CM = 5;
const AUTO_UPDATE_INTERVAL_MS = 180;
const AUTO_ANGLE_DEADBAND = 3;
const SERVO_MIN_ANGLE = 0;
const SERVO_MAX_ANGLE = 180;
const DEFAULT_SERVO_LIMIT = 120;
const DEFAULT_SERVO_SPEED = 30;
const SERIAL_BAUD_RATE = 115200;
const SERIAL_BOOT_MS = 2000;
const SERIAL_RETRY_MS = 1000;
const DEMO_STEP_MS = 4000;
// Demo mode starts by itself after this long with nobody near a sensor and no dashboard input.
// The dashboard can change it while the server runs.
const DEFAULT_DEMO_IDLE_MS = 10_000;
const MAX_DEMO_IDLE_SECONDS = 3600;
// Consecutive readings inside the proximity range that count as someone approaching.
const APPROACH_READINGS = 3;
const PROFILE_BODY_LIMIT = 3 * 1024 * 1024;
const PROFILE_ONLINE_MS = 15_000;
const PROFILE_EXPIRY_MS = 10 * 60_000;
const DEFAULT_PROFILES_FILE = new URL('./profiles.json', import.meta.url);
const pageFile = new URL('./index.html', import.meta.url);
const uiAssets = new Map([
  ['/ui/controls.js', ['controls.js', 'text/javascript; charset=utf-8']],
  ['/ui/styles.css', ['styles.css', 'text/css; charset=utf-8']],
]);
const liveReload = process.argv.includes('--dev');
let revision = liveReload ? randomUUID() : '';
let page = readFileSync(pageFile, 'utf8');

if (liveReload) {
  watchFile(pageFile, { interval: 250, persistent: false }, () => {
    try {
      const updated = readFileSync(pageFile, 'utf8');
      if (!updated || updated === page) return;
      page = updated;
      revision = randomUUID();
    } catch (error) {
      if (error.code !== 'ENOENT') console.error('Could not reload index.html:', error.message);
    }
  });
}

function reply(response, code, body = '', type = 'text/plain; charset=utf-8') {
  response.writeHead(code, {
    'Content-Type': type,
    'Cache-Control': 'no-store',
    'Content-Length': Buffer.isBuffer(body) ? body.length : Buffer.byteLength(body),
  });
  response.end(body);
}

function profileId(value) {
  if (typeof value !== 'string' || value.length !== 36
      || !/^[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}$/i.test(value)) return null;
  return value.toLowerCase();
}

function readProfile(value) {
  const name = typeof value?.name === 'string' ? value.name.trim() : '';
  if (!name || name.length > 200 || [...name].length > 100) return null;
  const { place, photo, flower } = value;
  if (flower !== undefined && flower !== 1 && flower !== 2) return null;
  if (!Number.isInteger(place?.id) || typeof place.name !== 'string'
      || !Number.isFinite(place.latitude) || Math.abs(place.latitude) > 90
      || !Number.isFinite(place.longitude) || Math.abs(place.longitude) > 180) return null;

  const { id, name: placeName, latitude, longitude } = place;
  const location = { id, name: placeName, latitude, longitude };
  for (const key of ['admin1', 'country']) {
    if (place[key] === undefined) continue;
    if (place[key] !== null && typeof place[key] !== 'string') return null;
    location[key] = place[key];
  }

  let bytes = null;
  if (photo != null) {
    if (typeof photo !== 'string') return null;
    bytes = Buffer.from(photo, 'base64');
    if (bytes[0] !== 0xff || bytes[1] !== 0xd8 || bytes[2] !== 0xff
        || bytes.toString('base64') !== photo) return null;
  }
  const photoVersion = bytes ? createHash('sha256').update(bytes).digest('hex').slice(0, 12) : null;
  return { name, flower, place: location, photo: bytes, photoVersion };
}

function loadProfiles(file, onMigration) {
  let contents;
  try {
    contents = readFileSync(file, 'utf8');
  } catch (error) {
    if (error.code !== 'ENOENT') console.error('Could not read profiles:', error.message);
    return { profiles: new Map(), removed: new Set() };
  }

  try {
    const data = JSON.parse(contents);
    const { profiles: records, removed: ids } = Array.isArray(data) ? { profiles: data, removed: [] } : data;
    if (!Array.isArray(ids)) throw new Error('Invalid removed list');
    const removed = new Set();
    for (const value of ids) {
      const id = profileId(value);
      if (!id || removed.has(id)) throw new Error('Invalid removed ID');
      removed.add(id);
    }
    if (!Array.isArray(records) || records.length > 2) throw new Error('Invalid profile list');
    const profiles = new Map();
    const available = new Set([1, 2]);
    for (const record of records) {
      const id = profileId(record?.id);
      const profile = readProfile(record);
      const lastSeen = record?.lastSeen;
      if (!id || !profile || removed.has(id) || profiles.has(id) || !Number.isSafeInteger(lastSeen) || lastSeen < 0) {
        throw new Error('Invalid stored profile');
      }
      if (profile.flower !== undefined && !available.delete(profile.flower)) {
        throw new Error('Duplicate stored flower');
      }
      profiles.set(id, { ...profile, lastSeen, seenSinceStartup: false });
    }
    for (const profile of profiles.values()) {
      if (profile.flower !== undefined) continue;
      profile.flower = available.values().next().value;
      available.delete(profile.flower);
      onMigration();
    }
    return { profiles, removed };
  } catch (error) {
    console.error('Could not load profiles:', error.message);
    try {
      renameSync(file, file + '.bak-' + randomUUID());
    } catch (backupError) {
      console.error('Could not move corrupt profiles aside:', backupError.message);
    }
    return { profiles: new Map(), removed: new Set() };
  }
}

function receiveProfile(request, response, onProfile) {
  const chunks = [];
  let size = 0;
  request.on('error', () => { chunks.length = 0; });
  request.on('data', chunk => {
    if (size > PROFILE_BODY_LIMIT) return;
    size += chunk.length;
    if (size > PROFILE_BODY_LIMIT) {
      chunks.length = 0;
      response.setHeader('Connection', 'close');
      return reply(response, 413, 'Profile body too large');
    }
    chunks.push(chunk);
  });
  request.on('end', () => {
    if (size > PROFILE_BODY_LIMIT || !request.complete || response.destroyed) return;
    let profile;
    try {
      profile = readProfile(JSON.parse(Buffer.concat(chunks).toString('utf8')));
    } catch {
      return reply(response, 400, 'Invalid profile');
    }
    if (!profile) return reply(response, 400, 'Invalid profile');
    onProfile(profile);
  });
}

function createProfileHandler(file) {
  let migrated = false;
  const { profiles, removed } = loadProfiles(file, () => { migrated = true; });
  let saves = Promise.resolve();

  function save() {
    saves = saves.then(async () => {
      const records = Array.from(profiles, ([id, { name, flower, place, photo, lastSeen }]) =>
        ({ id, name, flower, place, photo: photo?.toString('base64') ?? null, lastSeen }));
      await writeFile(file + '.tmp', JSON.stringify({ profiles: records, removed: [...removed] }));
      await rename(file + '.tmp', file);
    }).catch(error => console.error('Could not save profiles:', error.message));
    return saves;
  }

  if (migrated) save();

  function handleProfiles(request, response, { pathname, searchParams }) {
    const { method } = request;
    if (pathname === '/profiles') {
      if (method !== 'GET') return reply(response, 405, 'Method not allowed');
      const id = profileId(searchParams.get('id'));
      if (!id) return reply(response, 400, 'Invalid profile ID');
      if (removed.has(id)) return reply(response, 410, 'Removed from garden');
      const now = Date.now();
      const caller = profiles.get(id);
      if (caller) Object.assign(caller, { lastSeen: now, seenSinceStartup: true });
      const list = Array.from(profiles, ([id, { name, flower, place, photoVersion, lastSeen, seenSinceStartup }]) =>
        ({ id, name, flower, place, photoVersion, online: seenSinceStartup && now - lastSeen < PROFILE_ONLINE_MS }));
      list.sort((a, b) => a.flower - b.flower);
      return reply(response, 200, JSON.stringify(list), 'application/json');
    }

    const match = /^\/profiles\/([^/]+)(\/photo)?$/.exec(pathname);
    if (!match) return reply(response, 404, 'Not found');
    const id = profileId(match[1]);
    if (!id) return reply(response, 400, 'Invalid profile ID');
    if (match[2]) {
      if (method !== 'GET') return reply(response, 405, 'Method not allowed');
      const photo = profiles.get(id)?.photo;
      return photo ? reply(response, 200, photo, 'image/jpeg') : reply(response, 404, 'Photo not found');
    }
    if (method === 'DELETE') {
      if (searchParams.has('by')) {
        if (!profiles.has(id)) return reply(response, 404, 'Profile not found');
        const remover = profileId(searchParams.get('by'));
        if (remover === id || !profiles.has(remover)) return reply(response, 400, 'Invalid remover');
        removed.add(id);
      } else {
        removed.delete(id);
      }
      profiles.delete(id);
      return save().then(() => reply(response, 204));
    }
    if (method !== 'PUT') return reply(response, 405, 'Method not allowed');

    if (removed.has(id)) return reply(response, 410, 'Removed from garden');
    return receiveProfile(request, response, profile => {
      // The other phone may have removed this profile while the body was arriving.
      if (removed.has(id)) return reply(response, 410, 'Removed from garden');
      const now = Date.now();
      let flower = profile.flower ?? profiles.get(id)?.flower;
      const entries = [...profiles];
      if (flower !== undefined) {
        const owner = entries.find(([otherId, other]) => otherId !== id && other.flower === flower);
        if (owner) {
          if (now - owner[1].lastSeen <= PROFILE_EXPIRY_MS) return reply(response, 409, 'Flower taken');
          profiles.delete(owner[0]);
        }
      } else if (profiles.size >= 2) {
        const [oldestId, oldest] = entries.sort((a, b) => a[1].lastSeen - b[1].lastSeen)[0];
        if (now - oldest.lastSeen <= PROFILE_EXPIRY_MS) return reply(response, 409, 'Profile limit reached');
        flower = oldest.flower;
        profiles.delete(oldestId);
      } else {
        flower = entries.some(([, other]) => other.flower === 1) ? 2 : 1;
      }
      profiles.set(id, { ...profile, flower, lastSeen: now, seenSinceStartup: true });
      return save().then(() => reply(response, 204));
    });
  }

  function profileNamesByFlower() {
    return Object.fromEntries(Array.from(profiles.values(), ({ flower, name }) => [flower, name]));
  }

  return { handleProfiles, profileNamesByFlower };
}

function createFlowerController(writeCommand, isConnected) {
  const state = { cm: null, angle: 90, auto: true, sens: 2, speed: null };
  const distanceHistory = [];
  const recentDistances = [];
  let distanceLimits = null;
  let reversedOpening = false;
  let servoLimit = DEFAULT_SERVO_LIMIT;
  let reportedLimit = null;
  let limitSyncQueued = false;
  let directionSyncQueued = false;
  let calibratedAuto = true;
  let lastAutoAngle = null;
  let lastAutoUpdate = -Infinity;
  let proximityCm = null;
  let missingEchoSince = null;
  let echoTimeout = null;
  let waitingForStableDistance = true;
  let autoUpdateQueued = false;
  let nativeAutoStopQueued = false;
  let writes = Promise.resolve();

  function currentLimits() {
    return distanceLimits ?? { open: 30, closed: 180 };
  }

  function queueAutoUpdate() {
    if (!calibratedAuto || autoUpdateQueued || !isConnected()) return;
    autoUpdateQueued = true;
    writes = writes.then(async () => {
      autoUpdateQueued = false;
      const now = performance.now();
      if (!calibratedAuto || !isConnected() || proximityCm === null || state.cm === null
          || now - lastAutoUpdate < AUTO_UPDATE_INTERVAL_MS) return;
      let opening = 0;
      if (proximityCm < 0) {
        if (now - missingEchoSince < AUTO_ECHO_TIMEOUT_MS) return;
      } else {
        const samples = recentDistances
          .filter(([time]) => now - time <= AUTO_SAMPLE_WINDOW_MS)
          .map(([, cm]) => cm);
        if (samples.length < 3) return;
        if (waitingForStableDistance) {
          const latest = samples.slice(-3);
          if (Math.max(...latest) - Math.min(...latest) > AUTO_RECOVERY_SPREAD_CM) return;
          waitingForStableDistance = false;
        }
        samples.sort((a, b) => a - b);
        const middle = Math.floor(samples.length / 2);
        const cm = (samples[middle] + samples[Math.floor((samples.length - 1) / 2)]) / 2;
        const { open, closed } = currentLimits();
        const t = Math.max(0, Math.min(1, (cm - closed) / (open - closed)));
        // Quintic easing makes small movements near the endpoints gentler.
        opening = t ** 3 * (t * (6 * t - 15) + 10);
      }
      const travel = servoLimit - SERVO_MIN_ANGLE;
      const angle = Math.round(SERVO_MIN_ANGLE + travel * (reversedOpening ? 1 - opening : opening));
      if (angle === lastAutoAngle || (lastAutoAngle !== null
          && angle > SERVO_MIN_ANGLE && angle < servoLimit
          && Math.abs(angle - lastAutoAngle) < AUTO_ANGLE_DEADBAND)) return;
      await writeCommand(String(angle));
      lastAutoAngle = angle;
      lastAutoUpdate = now;
    }).catch(error => console.error('Auto distance control:', error.message));
  }

  function readTelemetry(line) {
    const match = /^DIST (-?\d+) ANGLE (\d+) MODE ([AM]) SENS (\d+)(?: SPEED (\d+))?(?: CAP (\d+))?(?: REV ([01]))?$/.exec(line.trim());
    if (!match) return;
    const [, cm, angle, mode, sens, speed, cap, direction] = match;
    if (direction !== undefined && Boolean(Number(direction)) !== reversedOpening && !directionSyncQueued) {
      directionSyncQueued = true;
      writes = writes.then(() => writeCommand(reversedOpening ? 'R1' : 'R0'))
        .catch(error => console.error('LED direction sync:', error.message))
        .finally(() => { directionSyncQueued = false; });
    }
    reportedLimit = cap === undefined ? null : Number(cap);
    if (reportedLimit !== null && reportedLimit !== servoLimit && !limitSyncQueued) {
      limitSyncQueued = true;
      writes = writes.then(async () => {
        try {
          if (reportedLimit !== null && reportedLimit !== servoLimit) await writeCommand('C' + servoLimit);
        } finally {
          limitSyncQueued = false;
        }
      }).catch(error => console.error('Servo clamp sync:', error.message));
    }
    Object.assign(state, { cm: Number(cm), angle: Number(angle), auto: mode === 'A',
      sens: Number(sens), speed: speed === undefined ? null : Number(speed) });
    const now = performance.now();
    while (distanceHistory.length && now - distanceHistory[0][0] > DISTANCE_HISTORY_MS) distanceHistory.shift();
    distanceHistory.push([now, state.cm, state.angle]);
    // The firmware starts in local Auto after a reset. Stop it before driving from the other board.
    if (mode === 'A' && calibratedAuto && !nativeAutoStopQueued) {
      nativeAutoStopQueued = true;
      writes = writes.then(async () => {
        try {
          if (state.auto && calibratedAuto) {
            await writeCommand('M');
            lastAutoAngle = null;
            lastAutoUpdate = -Infinity;
          }
        } finally {
          nativeAutoStopQueued = false;
        }
      }).catch(error => console.error('Stop local Arduino auto mode:', error.message));
    }
    queueAutoUpdate();
    return state.cm;
  }

  function readProximity(cm) {
    if (cm === undefined) return;
    proximityCm = cm;
    if (cm >= 0) {
      missingEchoSince = null;
      clearTimeout(echoTimeout);
      echoTimeout = null;
      recentDistances.push([performance.now(), cm]);
      if (recentDistances.length > 5) recentDistances.shift();
    } else {
      if (missingEchoSince === null) {
        missingEchoSince = performance.now();
        echoTimeout = setTimeout(queueAutoUpdate, AUTO_ECHO_TIMEOUT_MS + 1).unref();
      }
      waitingForStableDistance = true;
      recentDistances.length = 0;
    }
    queueAutoUpdate();
  }

  function summary() {
    return {
      ...state,
      auto: calibratedAuto || state.auto,
      mode: calibratedAuto || state.auto ? 'auto' : 'manual',
      limits: currentLimits(),
      servoLimit,
      servoClampSupported: reportedLimit !== null,
    };
  }

  function distanceSnapshot(now) {
    return distanceHistory
      .filter(([time]) => now - time <= DISTANCE_HISTORY_MS)
      .map(([time, cm, angle]) => [now - time, cm, angle]);
  }

  function snapshot(now) {
    const flowerAngles = reversedOpening
        ? { closed: servoLimit, open: SERVO_MIN_ANGLE }
        : { closed: SERVO_MIN_ANGLE, open: servoLimit };
    const closeRemainingMs = calibratedAuto && missingEchoSince !== null
        ? Math.max(0, AUTO_ECHO_TIMEOUT_MS - (now - missingEchoSince))
        : null;
    return { ...summary(), distance: distanceSnapshot(now), flowerAngles, closeRemainingMs };
  }

  function handleRequest(request, response, { pathname, searchParams }, ports, second, profileNamesByFlower, demoState = {}) {
    if (request.method === 'GET' && pathname === '/state') {
      const now = performance.now();
      const secondState = second?.snapshot(now);
      const flower2 = secondState?.cm != null ? secondState : undefined;
      return reply(response, 200, JSON.stringify({
        ...snapshot(now), revision, flower2, ports, profileNames: profileNamesByFlower(), ...demoState,
      }), 'application/json');
    }
    if (request.method !== 'POST') return reply(response, 404, 'Not found');

    const value = (searchParams.get('value') ?? '').trim();
    let limits;
    let newServoLimit;
    let command;
    if (pathname === '/servo-limit') {
      newServoLimit = Number(value);
      if (!Number.isInteger(newServoLimit) || newServoLimit < 1 || newServoLimit > SERVO_MAX_ANGLE) {
        return reply(response, 400, 'Enter a whole angle from 1° to 180°.');
      }
    } else if (pathname === '/speed') {
      const speed = Number(value);
      if (!Number.isInteger(speed) || speed < 25 || speed > 200) {
        return reply(response, 400, 'Servo speed must be between 25% and 200%.');
      }
      command = 'V' + speed;
    } else if (pathname === '/distance-limits') {
      const open = Number(searchParams.get('open'));
      const closed = Number(searchParams.get('closed'));
      if (![open, closed].every(cm => Number.isInteger(cm) && cm >= 1) || open === closed) {
        return reply(response, 400, 'Enter two different positive distances in whole centimeters.');
      }
      limits = { open, closed };
    } else if (pathname === '/mode' && ['auto', 'manual'].includes(value)) {
      command = value === 'auto' ? 'A' : 'M';
    } else if (['/angle', '/sensitivity'].includes(pathname)) {
      if (!/^[+-]?\d+$/.test(value)) return reply(response, 400, 'value must be a number');
      const number = Number(value);
      command = pathname === '/sensitivity'
        ? 'S' + Math.min(10, Math.max(1, number))
        : String(Math.max(SERVO_MIN_ANGLE, number));
    } else {
      return reply(response, 404, 'Not found');
    }

    writes = writes.then(async () => {
      if (pathname === '/speed' && state.speed === null) {
        return reply(response, 409, 'Upload the updated Arduino sketch to enable speed control.');
      }
      if (newServoLimit !== undefined) {
        try {
          if (newServoLimit !== servoLimit && reportedLimit !== null) {
            await writeCommand('C' + newServoLimit);
          } else if (newServoLimit < servoLimit) {
            await writeCommand(String(Math.min(state.angle, newServoLimit)));
          }
        } catch (error) {
          return reply(response, 500, 'Arduino not responding: ' + error.message);
        }
        servoLimit = newServoLimit;
        lastAutoAngle = null;
        lastAutoUpdate = -Infinity;
        queueAutoUpdate();
        return reply(response, 204);
      }
      if (pathname === '/angle') {
        command = String(Math.min(servoLimit, Number(command)));
      }
      const enableCalibrated = Boolean(
        limits ? calibratedAuto || state.auto
          : pathname === '/mode' && value === 'auto'
      );
      try {
        if (enableCalibrated && !calibratedAuto) await writeCommand('M');
        else if (!enableCalibrated && command) await writeCommand(command);
      } catch (error) {
        return reply(response, 500, 'Arduino not responding: ' + error.message);
      }

      if (limits) {
        distanceLimits = limits;
        if (searchParams.get('flip') === '1') reversedOpening = !reversedOpening;
      }
      if (limits || pathname === '/mode' || pathname === '/angle') {
        calibratedAuto = enableCalibrated;
        lastAutoAngle = null;
        lastAutoUpdate = -Infinity;
      }
      if (pathname === '/mode' || pathname === '/angle') {
        state.auto = command === 'A' && !calibratedAuto;
      }
      if (calibratedAuto) queueAutoUpdate();
      reply(response, 204);
    }).catch(error => console.error(error));
  }

  // Demo mode: move straight to fully open or fully closed, outside Proximity.
  function demoMove(open) {
    writes = writes.then(async () => {
      if (!isConnected()) return;
      calibratedAuto = false;
      state.auto = false;
      await writeCommand(String(open !== reversedOpening ? servoLimit : SERVO_MIN_ANGLE));
    }).catch(error => console.error('Demo mode:', error.message));
  }

  function wasProximity() {
    return calibratedAuto;
  }

  // Leave demo mode in the mode the flower had before it started.
  function endDemo(proximity) {
    writes = writes.then(() => {
      calibratedAuto = proximity;
      lastAutoAngle = null;
      lastAutoUpdate = -Infinity;
      if (proximity) queueAutoUpdate();
    });
  }

  return { readTelemetry, readProximity, summary, snapshot, handleRequest, demoMove, wasProximity, endDemo };
}

// The flowers take turns: one opens while the other closes, then they swap.
function createDemo(flowers) {
  let timer = null;
  let firstOpens = true;
  let previousModes = [];

  function step() {
    const active = flowers();
    active.forEach((flower, index) => flower.demoMove(index === 0 ? firstOpens : !firstOpens));
    firstOpens = !firstOpens;
  }

  return {
    get active() { return timer !== null; },
    start() {
      if (timer) return;
      previousModes = flowers().map(flower => [flower, flower.wasProximity()]);
      firstOpens = true;
      step();
      timer = setInterval(step, DEMO_STEP_MS);
      timer.unref();
    },
    // restore = false when a control press on a flower ends the demo: that press sets the mode.
    stop(restore = true) {
      if (!timer) return;
      clearInterval(timer);
      timer = null;
      if (restore) for (const [flower, proximity] of previousModes) flower.endDemo(proximity);
      previousModes = [];
    },
  };
}

function writeSerial(arduino, command) {
  if (!arduino.isOpen) throw new Error('Arduino serial port is closed');
  return new Promise((resolve, reject) => {
    arduino.write(command + '\n', error => error ? reject(error) : resolve());
  });
}

export function createServoServer(arduino, profilesFile = DEFAULT_PROFILES_FILE, secondArduino = arduino) {
  const { handleProfiles, profileNamesByFlower } = createProfileHandler(profilesFile instanceof URL ? fileURLToPath(profilesFile) : profilesFile);
  const first = createFlowerController(command => writeSerial(arduino, command), () => arduino.isOpen);
  const second = createFlowerController(command => writeSerial(secondArduino, '2:' + command), () => secondArduino.isOpen);
  const boards = [...new Set([arduino, secondArduino])];
  const demo = createDemo(() => second.summary().cm === null ? [first] : [first, second]);
  let lastActivity = Date.now();
  let demoIdleMs = DEFAULT_DEMO_IDLE_MS;
  const recentReadings = [[], []];

  // Someone inside a sensor's proximity range (the range of the flower it opens)
  // counts as activity and ends the demo.
  function watchForApproach(sensor, cm, drivenFlower) {
    if (cm === undefined) return;
    const readings = recentReadings[sensor];
    readings.push(cm);
    if (readings.length > APPROACH_READINGS) readings.shift();
    const { open, closed } = drivenFlower.summary().limits;
    const farthest = Math.max(open, closed);
    if (readings.length < APPROACH_READINGS || !readings.every(value => value >= 0 && value < farthest)) return;
    lastActivity = Date.now();
    if (demo.active) {
      demo.stop();
      console.log('Someone approached flower ' + (sensor + 1) + ': demo mode off');
    }
  }

  function demoState() {
    return { demo: demo.active, demoStartsInMs: demoStartsIn(), demoDelaySeconds: demoIdleMs / 1000 };
  }

  // Time left before the demo starts by itself, or null while it runs or no flower reports.
  function demoStartsIn() {
    if (demo.active || first.summary().cm === null) return null;
    return Math.max(0, demoIdleMs - (Date.now() - lastActivity));
  }

  const idleCheck = setInterval(() => {
    if (demo.active || first.summary().cm === null || Date.now() - lastActivity < demoIdleMs) return;
    demo.start();
    console.log('Nobody nearby for ' + demoIdleMs / 1000 + ' s: demo mode on');
  }, 250);
  idleCheck.unref();

  arduino.on('line', line => {
    if (line.startsWith('2:')) return;
    const cm = first.readTelemetry(line);
    second.readProximity(cm);
    watchForApproach(0, cm, second);
  });
  secondArduino.on('line', line => {
    if (!line.startsWith('2:')) return;
    const cm = second.readTelemetry(line.slice(2));
    first.readProximity(cm);
    watchForApproach(1, cm, first);
  });

  return createServer((request, response) => {
    const url = new URL(request.url, 'http://localhost');
    const { pathname, searchParams } = url;
    if (request.method === 'GET' && pathname === '/') {
      return reply(response, 200, page.replace('__PAGE_REVISION__', revision), 'text/html; charset=utf-8');
    }
    if (request.method === 'GET' && pathname === '/connection-addresses') {
      const addresses = Object.values(networkInterfaces()).flat()
        .filter(address => address.family === 'IPv4' && !address.internal)
        .map(address => 'http://' + address.address + ':' + request.socket.localPort);
      return reply(response, 200, JSON.stringify([...new Set(addresses)]), 'application/json');
    }
    if (request.method === 'GET' && uiAssets.has(pathname)) {
      const [name, type] = uiAssets.get(pathname);
      try {
        return reply(response, 200, readFileSync(new URL('./dist/' + name, import.meta.url)), type);
      } catch (error) {
        if (error.code !== 'ENOENT') console.error(error);
        return reply(response, 503, 'Dashboard assets unavailable. Run npm run build.');
      }
    }
    if (pathname === '/profiles' || pathname.startsWith('/profiles/')) {
      return handleProfiles(request, response, url);
    }
    // Any dashboard or app control counts as activity and restarts the idle timer.
    if (request.method === 'POST') lastActivity = Date.now();
    if (pathname === '/demo-delay') {
      if (request.method !== 'POST') return reply(response, 404, 'Not found');
      const seconds = Number(searchParams.get('value'));
      if (!Number.isInteger(seconds) || seconds < 1 || seconds > MAX_DEMO_IDLE_SECONDS) {
        return reply(response, 400, 'Enter a whole number of seconds from 1 to ' + MAX_DEMO_IDLE_SECONDS + '.');
      }
      demoIdleMs = seconds * 1000;
      return reply(response, 204);
    }
    if (pathname === '/demo') {
      if (request.method !== 'POST') return reply(response, 404, 'Not found');
      const value = searchParams.get('value');
      if (value === 'on') demo.start();
      else if (value === 'off') demo.stop();
      else return reply(response, 400, 'value must be on or off');
      return reply(response, 204);
    }
    // Choosing a mode or an angle for a flower ends the demo.
    if (request.method === 'POST' && (pathname === '/mode' || pathname === '/angle')) demo.stop();
    const ports = pathname === '/state' && request.method === 'GET'
      ? boards.map((board, index) => ({
        path: board.path,
        connected: Boolean(board.isOpen),
        baudRate: board.baudRate,
        flowers: boards.length === 1 && second.summary().cm !== null ? [1, 2] : [index + 1],
      }))
      : undefined;
    const flower = searchParams.get('flower');
    if (flower === '2') {
      if (second.summary().cm === null) return reply(response, 404, 'Flower 2 is unavailable.');
      return second.handleRequest(request, response, url, ports, undefined, profileNamesByFlower, demoState());
    }
    if (flower !== null && flower !== '1') return reply(response, 400, 'Unknown flower.');

    return first.handleRequest(request, response, url, ports, second, profileNamesByFlower, demoState());
  });
}

export function createArduinoConnection(path, speedCommand, {
  makePort = () => new SerialPort({ path, baudRate: SERIAL_BAUD_RATE, autoOpen: false }),
  bootMs = SERIAL_BOOT_MS,
  retryMs = SERIAL_RETRY_MS,
} = {}) {
  const connection = new EventEmitter();
  connection.path = path;
  connection.baudRate = SERIAL_BAUD_RATE;
  let active;
  let ready = false;
  let stopped = false;
  let retry;

  Object.defineProperty(connection, 'isOpen', {
    get: () => ready && active?.isOpen && !active.destroyed,
  });
  connection.write = (data, done) => active.write(data, done);

  function scheduleRetry() {
    if (stopped || retry) return;
    retry = setTimeout(async () => {
      retry = undefined;
      try {
        await open();
        if (connection.isOpen) console.log(path + ': Arduino reconnected');
      } catch (error) {
        if (stopped) return;
        console.error(path + ': Reconnect failed: ' + error.message);
        scheduleRetry();
      }
    }, retryMs);
  }

  function close(port) {
    if (port.isOpen) port.close(error => {
      if (error) console.error(path + ': ' + error.message);
    });
  }

  async function open() {
    const port = makePort();
    active = port;
    const parser = new ReadlineParser();
    port.on('error', error => console.error(path + ': ' + error.message));
    port.once('close', error => {
      port.unpipe(parser);
      parser.destroy();
      if (active !== port || !ready) return;
      ready = false;
      connection.emit('disconnect');
      if (stopped) return;
      console.error(path + ': Arduino disconnected' + (error ? ': ' + error.message : ''));
      scheduleRetry();
    });
    try {
      await new Promise((resolve, reject) => port.open(error => error ? reject(error) : resolve()));
      // Opening the port can reset the UNO.
      if (!stopped) await delay(bootMs);
      if (stopped) {
        close(port);
        return;
      }
      await writeSerial(port, speedCommand);
      if (stopped) return;
      if (!port.isOpen || port.destroyed) throw new Error('Arduino disconnected during startup');
      ready = true;
      parser.on('data', line => {
        if (connection.isOpen && active === port) connection.emit('line', line);
      });
      port.pipe(parser);
    } catch (error) {
      close(port);
      throw error;
    }
  }

  connection.open = open;
  connection.stop = () => {
    stopped = true;
    ready = false;
    clearTimeout(retry);
    if (active) close(active);
  };
  return connection;
}

// Acknowledge the physical measurement before starting the quiet interval.
export function scheduleSensorPings(boards) {
  const ready = new Set();
  let next = 0;
  let waiting = false;
  let timer;

  function schedule(ms) {
    clearTimeout(timer);
    timer = setTimeout(ping, ms);
    timer.unref();
  }

  function ping() {
    if (ready.size !== boards.length || !boards.every(board => board.isOpen)) return;
    waiting = true;
    // Retry the same sensor if a reply is lost.
    schedule(1000);
    writeSerial(boards[next], next === 0 ? 'PING' : '2:PING')
      .catch(error => console.error('Sensor ping:', error.message));
  }

  boards.forEach((board, index) => {
    board.on('line', line => {
      const reply = line.trim();
      if (reply === 'PING READY' && !ready.has(board)) {
        ready.add(board);
        if (ready.size === boards.length) schedule(60);
      } else if (reply === 'PING DONE' && waiting && index === next) {
        waiting = false;
        next = 1 - next;
        schedule(60);
      }
    });
    board.on('disconnect', () => {
      ready.delete(board);
      clearTimeout(timer);
      waiting = false;
    });
  });
}

async function main() {
  const port = Number(process.env.PORT ?? 8000);
  const paths = process.argv.slice(2).filter(arg => arg !== '--dev');
  if (paths.length > 2) throw new Error('Usage: npm start -- [flower1-port [flower2-port]]');
  if (!paths.length) {
    const detected = (await SerialPort.list()).find(({ path }) =>
      /^(?:\/dev\/(?:(?:cu|tty)\.usb(?:modem|serial)|tty(?:ACM|USB))|COM\d+$)/i.test(path)
    )?.path;
    if (!detected) throw new Error('No Arduino found. Plug it in or run npm start -- /dev/cu.usbmodemXXXX');
    paths.push(detected.replace(/^\/dev\/tty\.usb/, '/dev/cu.usb'));
  }
  if (paths.length === 2 && paths[0].replace(/^\/dev\/tty\./, '/dev/cu.') === paths[1].replace(/^\/dev\/tty\./, '/dev/cu.')) {
    throw new Error('Specify a different serial port for each Arduino.');
  }

  const boards = paths.map((path, index) =>
    createArduinoConnection(path, (index === 0 ? 'V' : '2:V') + DEFAULT_SERVO_SPEED + (paths.length === 2 ? ' POLL LED' : ' LED')));
  if (boards.length === 2) scheduleSensorPings(boards);
  function closeBoards() {
    for (const board of boards) board.stop();
  }

  const [arduino, secondArduino] = boards;
  try {
    await Promise.all(boards.map((board, index) => {
      console.log('Opening Arduino for Flower ' + (index + 1) + ' on ' + paths[index]);
      return board.open();
    }));
  } catch (error) {
    closeBoards();
    throw error;
  }
  const server = createServoServer(arduino, DEFAULT_PROFILES_FILE, secondArduino);
  server.on('error', error => {
    console.error(error.code === 'EADDRINUSE'
      ? 'Port ' + port + ' is already in use. Stop the old server and run npm start again.'
      : error.message);
    process.exitCode = 1;
    closeBoards();
  });
  server.listen(port, '0.0.0.0', () => {
    console.log('Dashboard on this computer: http://localhost:' + server.address().port);
    for (const address of Object.values(networkInterfaces()).flat()) {
      if (address.family === 'IPv4' && !address.internal) {
        console.log('Phone on the same Wi-Fi: http://' + address.address + ':' + server.address().port);
      }
    }
  });
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  main().catch(error => {
    console.error(error.message);
    process.exitCode = 1;
  });
}
