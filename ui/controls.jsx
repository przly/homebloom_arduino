import React from 'react';
import { flushSync } from 'react-dom';
import { createRoot } from 'react-dom/client';
import { Button, Chip, Slider, Switch, ToggleButton, ToggleButtonGroup } from '@heroui/react';
import { Maximize2, Minimize2 } from 'lucide-react';
import QRCode from 'qrcode';

export async function mountAppConnection() {
  const canvas = document.getElementById('connectionQR');
  const status = document.getElementById('connectionStatus');
  const select = document.getElementById('connectionAddress');
  const { hostname, origin } = window.location;
  const isLoopback = /^(localhost\.?|127\..*|\[::1\]|0\.0\.0\.0)$/i.test(hostname);

  async function showAddress(address) {
    const text = document.createElement('code');
    text.textContent = address;
    status.replaceChildren('Manual entry: ', text);
    try {
      await QRCode.toCanvas(canvas, address, { width: 184, margin: 4 });
      canvas.hidden = false;
    } catch {
      canvas.hidden = true;
      status.prepend('QR code unavailable. ');
    }
  }

  if (!isLoopback) {
    await showAddress(origin);
    return;
  }

  try {
    const response = await fetch('/connection-addresses');
    if (!response.ok) throw new Error('Server addresses unavailable');
    const addresses = await response.json();
    if (addresses.length === 0) {
      status.textContent = 'Connect this computer to Wi-Fi, then reload to get a QR code.';
      return;
    }

    if (addresses.length > 1) {
      select.replaceChildren(...addresses.map(address => new Option(address, address)));
      document.getElementById('connectionAddressPicker').hidden = false;
      select.addEventListener('change', () => showAddress(select.value));
    }
    await showAddress(addresses[0]);
  } catch {
    status.textContent = 'Couldn’t load the server address. Reload to try again.';
  }
}

export function mountDemoToggle(slot, onChange) {
  const root = createRoot(slot);
  let on = null, disabled = true;
  function render() {
    root.render(
      <Switch isSelected={Boolean(on)} isDisabled={disabled} onChange={next => { on = next; render(); onChange(next); }}>
        <Switch.Content>
          <Switch.Control><Switch.Thumb /></Switch.Control>
          <span className="label">Demo mode</span>
        </Switch.Content>
      </Switch>
    );
  }
  render();
  return function setDemo(next, available = true) {
    if (next === on && !available === disabled) return;
    on = next;
    disabled = !available;
    render();
  };
}

export function mountArduinoStatus(slot) {
  const root = createRoot(slot);
  return function renderStatus(ports, offline) {
    if (!ports.length) {
      root.render(<p className="label">{offline ? 'Cannot reach the computer.' : 'Waiting for Arduino status…'}</p>);
      return;
    }

    root.render(
      <ul className="arduino-ports" role="list">
        {ports.map(({ path, connected, baudRate, flowers }, index) => {
          const status = offline ? 'Status unavailable' : connected ? 'Connected' : 'Disconnected';
          return (
            <li className="arduino-port" key={path || index}>
              <div className="arduino-port-header">
                <strong>{ports.length > 1 ? `Arduino ${index + 1}` : 'Arduino'}</strong>
                <Chip color={!offline && connected ? 'success' : 'danger'} variant="soft">{status}</Chip>
              </div>
              <dl className="arduino-port-details">
                <dt>Port</dt><dd><code>{path || 'Unavailable'}</code></dd>
                {flowers?.length > 0 && <>
                  <dt>{flowers.length > 1 ? 'Flowers' : 'Flower'}</dt><dd>{flowers.join(' and ')}</dd>
                </>}
                {Number.isFinite(baudRate) && <>
                  <dt>Baud rate</dt><dd>{baudRate.toLocaleString()}</dd>
                </>}
              </dl>
            </li>
          );
        })}
      </ul>
    );
  };
}

export function mountEndpointChip(slot, endpoint, onPress) {
  const root = createRoot(slot);
  const label = endpoint === 'open' ? 'Fully open' : 'Fully closed';
  let active;
  return function setActive(next) {
    if (active === next) return;
    active = next;
    root.render(
      <button type="button" className="endpoint-button" onClick={onPress}>
        <Chip color={active ? 'accent' : 'default'} variant="soft">
          <Chip.Label>
            {label}
            {active && <span className="sr-only">, current position</span>}
          </Chip.Label>
        </Chip>
      </button>
    );
  };
}

export function mountModeGroup(slot, onSelect) {
  const root = createRoot(slot);
  let selectedMode;
  return function setMode(mode) {
    if (mode === selectedMode) return;
    selectedMode = mode;
    root.render(
      <ToggleButtonGroup aria-label="Control mode" selectionMode="single" disallowEmptySelection selectedKeys={[mode]}>
        <ToggleButton id="auto" onPress={() => onSelect('auto')}>Proximity</ToggleButton>
        <ToggleButton id="manual" onPress={() => onSelect('manual')}>
          <ToggleButtonGroup.Separator />
          Manual
        </ToggleButton>
      </ToggleButtonGroup>
    );
  };
}

export function mountSpeedPresets(slot, onSelect) {
  const root = createRoot(slot);
  const presets = [30, 50, 100, 200];
  let selectedSpeed;
  return function setSpeed(speed) {
    if (speed === selectedSpeed) return;
    selectedSpeed = speed;
    root.render(
      <ToggleButtonGroup aria-label="Servo speed" selectionMode="single" disallowEmptySelection
        isDisabled={speed === null} selectedKeys={presets.includes(speed) ? [speed] : []}>
        {presets.map(preset => (
          <ToggleButton key={preset} id={preset} onPress={() => onSelect(preset)}>
            {preset}%
          </ToggleButton>
        ))}
      </ToggleButtonGroup>
    );
  };
}

export function mountControls() {
  flushSync(() => {
    for (const slot of document.querySelectorAll('[data-endpoint-icon]')) {
      const Icon = slot.dataset.endpointIcon === 'open' ? Maximize2 : Minimize2;
      createRoot(slot).render(<Icon size={14} aria-hidden="true" />);
    }
    for (const native of document.querySelectorAll('button[data-hero]')) {
      const slot = document.createElement('span');
      slot.style.display = 'contents';
      native.replaceWith(slot);
      const root = createRoot(slot);
      root.render(
        <Button id={native.id || undefined} className={native.className}
          data-a={native.dataset.a} type={native.type} variant={native.dataset.hero || undefined}>
          {native.textContent}
        </Button>
      );
    }
  });
}

export function mountChartToggle(slot, onChange) {
  const color = `var(${slot.dataset.color})`;
  const label = slot.textContent;
  const root = createRoot(slot);
  let visible = true;
  function render() {
    root.render(
      <button type="button" className="chart-toggle" aria-pressed={visible} onClick={() => {
        visible = !visible;
        onChange(visible);
        render();
      }}>
        <Chip variant="soft" style={visible ? { backgroundColor: `color-mix(in srgb, ${color} 50%, transparent)` } : undefined}>
          <Chip.Label className="chart-chip-label">
            <span className="chart-chip-line" style={{ backgroundColor: visible ? color : 'currentColor' }} aria-hidden="true" />
            {label}
          </Chip.Label>
        </Chip>
      </button>
    );
  }
  render();
}

export function mountProximitySlider(slot, onChange, onCommit) {
  const root = createRoot(slot);
  let current;
  return function setLimits(limits) {
    if (limits.open === current?.open && limits.closed === current?.closed) return;
    current = limits;
    const endpoints = limits.open <= limits.closed ? ['open', 'closed'] : ['closed', 'open'];
    root.render(
      <Slider aria-label="Proximity range" minValue={1} maxValue={Math.max(300, limits.open, limits.closed)}
        formatOptions={{ style: 'unit', unit: 'centimeter' }} value={endpoints.map(endpoint => limits[endpoint])}
        onChange={values => {
          const next = { [endpoints[0]]: values[0], [endpoints[1]]: values[1] };
          if (next.open === next.closed) return;
          setLimits(next);
          onChange(next);
        }} onChangeEnd={onCommit}>
        <Slider.Track>
          <Slider.Fill />
          {endpoints.map((endpoint, index) => (
            <Slider.Thumb key={endpoint} index={index} aria-label={endpoint === 'open' ? 'Fully open' : 'Fully closed'} />
          ))}
        </Slider.Track>
      </Slider>
    );
  };
}

export function mountSlider(slot, { label, min, max, step = 1, initial, disabled = false, onChange, onCommit, smoothTelemetry = false }) {
  const root = createRoot(slot);
  let value = initial;
  function render() {
    const position = smoothTelemetry ? { '--servo-progress': (value - min) / (max - min) } : undefined;
    root.render(
      <Slider aria-label={label} value={value} minValue={min} maxValue={max} step={step}
        isDisabled={disabled} onChange={next => { setValue(next); onChange?.(next); }} onChangeEnd={onCommit}>
        <Slider.Track><Slider.Fill style={position} /><Slider.Thumb style={position} /></Slider.Track>
      </Slider>
    );
  }
  function setValue(next, fromTelemetry = false) {
    if (smoothTelemetry) slot.toggleAttribute('data-following-servo', fromTelemetry);
    next = Math.min(max, Math.max(min, Number(next)));
    if (next === value) return;
    value = next;
    render();
  }
  render();
  return {
    setValue,
    setMax(next) {
      if (max === next) return;
      max = next;
      value = Math.min(value, max);
      render();
    },
    isDragging: () => slot.querySelector('[data-slot="slider-thumb"][data-dragging="true"]') !== null,
    setDisabled(next) {
      if (disabled === next) return;
      disabled = next;
      render();
    },
  };
}
