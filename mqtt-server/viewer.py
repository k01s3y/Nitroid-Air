"""Read-only TLS MQTT viewer. Password is prompted and stays in process memory."""
import argparse
from datetime import datetime, timezone
import getpass
import json
import math
import ssl
import threading
import time
import uuid
from prepare import device_id


MEASUREMENTS = (
    ('co2_ppm', 'CO2', 'ppm'), ('temperature_c', 'Температура', '°C'),
    ('humidity_pct', 'Влажность', '%'), ('pressure_hpa', 'Давление', 'гПа'),
    ('illuminance_lux', 'Освещённость', 'лк'), ('voc_index', 'VOC', 'индекс'),
    ('nox_index', 'NOx', 'индекс'), ('distance_mm', 'Расстояние', 'мм'),
)


def format_state(payload, ident, retained=False, now=None):
    if len(payload) > 8192:
        raise ValueError('Сообщение слишком большое')
    state = json.loads(payload)
    if not isinstance(state, dict) or state.get('schema') != 1 or state.get('device_id') != ident:
        raise ValueError('Неизвестная схема или другой device_id')
    now = time.time() if now is None else now
    epoch = state.get('epoch')
    interval = state.get('interval_s', 30)
    interval = interval if isinstance(interval, (int, float)) and math.isfinite(interval) and interval > 0 else 30
    origin = 'сохранённое сообщение брокера' if retained else 'новое сообщение'
    lines = [f'{ident}: {origin}']
    if isinstance(epoch, (int, float)) and not isinstance(epoch, bool) and math.isfinite(epoch) and 0 < epoch <= now + 300:
        stamp = datetime.fromtimestamp(epoch, timezone.utc).strftime('%Y-%m-%d %H:%M:%S UTC')
        age = max(0, now - epoch)
        lines.append(f'Время прибора: {stamp}; возраст {age:.0f} с' + ('; ДАННЫЕ УСТАРЕЛИ' if age > max(120, interval * 3) else ''))
    else:
        lines.append('Время прибора неизвестно; свежесть сохранённых данных не подтверждена')
    for key, label, unit in MEASUREMENTS:
        value = state.get(key)
        valid = isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)
        lines.append(f'  {label}: {value:g} {unit}' if valid else f'  {label}: нет свежего значения')
    return '\n'.join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', required=True, help='TLS certificate DNS name, without mqtts://')
    parser.add_argument('--device', type=device_id, required=True)
    parser.add_argument('--port', type=int, default=8883)
    parser.add_argument('--cafile', help='Optional trusted public CA PEM; system trust is the default')
    parser.add_argument('--seconds', type=int, default=0, help='0 watches until Ctrl+C; 30 is a bounded smoke check')
    args = parser.parse_args()
    if args.seconds < 0 or not 1 <= args.port <= 65535:
        parser.error('Invalid timeout or port')
    if not __import__('sys').stdin.isatty():
        parser.error('Run in an interactive terminal so the password can be entered privately')
    import paho.mqtt.client as mqtt
    password = getpass.getpass(f'Пароль viewer-{args.device}: ')
    context = ssl.create_default_context(cafile=args.cafile)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,
                         client_id='viewer-' + uuid.uuid4().hex[:16], protocol=mqtt.MQTTv311)
    client.username_pw_set('viewer-' + args.device, password)
    del password
    client.tls_set_context(context)
    client.reconnect_delay_set(min_delay=2, max_delay=30)
    stopped = threading.Event()
    received = threading.Event()
    failed = threading.Event()
    base = f'nitroid-air/{args.device}'

    def on_connect(handle, userdata, flags, reason, properties):
        if reason.is_failure:
            print('Брокер отклонил подключение:', reason)
            failed.set(); stopped.set()
            return
        print('TLS подключён. Чтение только', base + '/state и /availability')
        handle.subscribe([(base + '/state', 1), (base + '/availability', 1)])

    def on_subscribe(handle, userdata, mid, reasons, properties):
        if any(reason.is_failure for reason in reasons):
            print('Подписка отклонена. Проверьте ACL и учётную запись просмотра.')
            failed.set(); stopped.set()

    def on_message(handle, userdata, message):
        if message.topic == base + '/availability':
            value = message.payload.decode('ascii', errors='replace')
            label = {'online': 'прибор подключён', 'offline': 'прибор отключён'}.get(value, 'неизвестный статус')
            print('Связь:', label, '(сохранённое)' if message.retain else '')
        elif message.topic == base + '/state':
            try:
                print(format_state(message.payload, args.device, message.retain), flush=True)
                received.set()
            except (ValueError, TypeError, OverflowError) as exc:
                print('Сообщение показаний пропущено:', type(exc).__name__)

    client.on_connect, client.on_subscribe, client.on_message = on_connect, on_subscribe, on_message
    try:
        client.connect(args.host, args.port, keepalive=60)
        client.loop_start()
        deadline = time.monotonic() + args.seconds if args.seconds else None
        while not stopped.wait(0.5):
            if deadline is not None and time.monotonic() >= deadline:
                break
    except KeyboardInterrupt:
        pass
    finally:
        client.disconnect()
        client.loop_stop()
    if not received.is_set():
        print('За время проверки сообщения показаний не получены.')
    return 0 if received.is_set() and not failed.is_set() else 1


if __name__ == '__main__':
    raise SystemExit(main())
