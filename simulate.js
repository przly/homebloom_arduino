import { execFileSync } from 'node:child_process';
import { EventEmitter } from 'node:events';
import { createServoServer } from './server.js';

if (process.argv.includes('--dev')) {
  execFileSync('npm', ['run', 'build'], { stdio: 'inherit' });
}

const flowers = [
  { prefix: '', angle: 90, mode: 'M', sensitivity: 2, speed: 30, cap: 120, period: 16000, offset: 0 },
  { prefix: '2:', angle: 90, mode: 'M', sensitivity: 2, speed: 30, cap: 120, period: 21000, offset: Math.PI },
];

const arduino = Object.assign(new EventEmitter(), {
  path: 'Simulator',
  isOpen: true,
  write(line, done) {
    const flower = flowers[line.startsWith('2:') ? 1 : 0];
    const command = line.slice(flower.prefix.length).trim();
    if (command === 'A' || command === 'M') {
      flower.mode = command;
    } else if (command.startsWith('S')) {
      flower.sensitivity = Number(command.slice(1));
    } else if (command.startsWith('V')) {
      flower.speed = Number(command.slice(1));
    } else if (command.startsWith('C')) {
      flower.cap = Number(command.slice(1));
      flower.angle = Math.min(flower.angle, flower.cap);
    } else {
      flower.angle = Math.min(Number(command), flower.cap);
    }
    done();
  },
});

const server = createServoServer(arduino, process.env.SIMULATE_PROFILES_FILE
  ?? new URL('./simulate-profiles.json', import.meta.url));
const port = Number(process.env.PORT ?? 8000);
server.once('error', error => {
  console.error(error.code === 'EADDRINUSE'
    ? 'Port ' + port + ' is already in use. Stop the other server or choose a different PORT.'
    : error.message);
  process.exitCode = 1;
});
server.listen(port, '0.0.0.0', () => {
  console.log('Simulated garden: http://localhost:' + server.address().port);

  const startedAt = performance.now();
  const readings = setInterval(() => {
    for (const { prefix, period, offset, angle, mode, sensitivity, speed, cap } of flowers) {
      const phase = ((performance.now() - startedAt) / period) * 2 * Math.PI + offset;
      const cm = Math.round(60 - 45 * Math.sin(phase));
      arduino.emit('line', `${prefix}DIST ${cm} ANGLE ${angle} MODE ${mode} SENS ${sensitivity} SPEED ${speed} CAP ${cap}`);
    }
  }, 100);
  server.once('close', () => clearInterval(readings));
});
