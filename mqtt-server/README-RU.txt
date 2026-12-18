Nitroid Air | MQTT на своём VPS

Для удалённого просмотра использую Mosquitto с TLS на порту 8883.
Веб-интерфейс прибора оставляю в домашней сети.

В примерах заменяю mqtt.example.org на свой домен, ABC123 на ID прибора
из префикса тем в настройках MQTT. ID состоит из шести символов 0–9 и A–F.

СЕРВЕР

1. На VPS с Ubuntu или Debian использую Docker Engine, Compose v2,
   Python 3 и OpenSSL. Направляю домен на VPS и получаю сертификат
   для этого имени. Если порт 80 занят, выбираю webroot или проверку DNS.

2. Копирую комплект на VPS. В папке с compose.yaml загружаю образ
   Mosquitto и создаю каталог runtime с правами доступа для прибора.

   sudo docker compose pull
   sudo python3 prepare.py --device ABC123

   Для нескольких приборов повторяю --device с каждым ID в одной команде.
   prepare.py запускаю один раз. Если runtime уже есть, добавляю в
   runtime/auth/acl права для нового ID по образцу существующего прибора.

3. Задаю два разных длинных пароля. Ввожу их по запросу скрипта.

   sudo sh password.sh device-ABC123
   sudo sh password.sh viewer-ABC123

   device-ABC123 использую только для публикации с прибора,
   viewer-ABC123 только для чтения. У каждого прибора своя пара.

4. Подставляю пути к цепочке сертификатов и закрытому ключу на VPS.

   sudo sh cert-install.sh mqtt.example.org /path/fullchain.pem /path/privkey.pem

5. Открываю для MQTT только TCP 8883. Проверяю правила провайдера
   и Docker, поскольку фильтров UFW может быть недостаточно.
   Оставляю доступ по SSH. Запускаю брокер и проверяю журнал.

   sudo docker compose config --quiet
   sudo docker compose up -d
   sudo docker compose logs --tail 50 broker

ПРИБОР

В доверенной домашней сети открываю «Настройки → MQTT».
Включаю публикацию показаний и заполняю поля.

   Сервер          mqtt.example.org
   Порт            8883
   Шифрование TLS  включено
   Пользователь    device-ABC123
   Пароль сервера  пароль прибора из шага 3
   Префикс тем     nitroid-air/ABC123

Для проверки TLS синхронизирую часы прибора. В прошивке уже есть
ISRG Root X1. Для другого центра сертификации вставляю его открытый
корневой сертификат в формате PEM. Закрытый ключ оставляю на VPS.
Нажимаю «Сохранить MQTT».

ПРОСМОТР С ТЕЛЕФОНА ИЛИ КОМПЬЮТЕРА

В MQTT Explorer или мобильном MQTT-клиенте указываю тот же домен,
порт 8883 и TLS с проверкой сертификата и имени сервера.
Вхожу как viewer-ABC123 с отдельным паролем и подписываюсь на две темы.

   nitroid-air/ABC123/state          Последние показания в JSON
   nitroid-air/ABC123/availability   online или offline

Брокер хранит последнее сообщение каждой темы. Проверяю время замера
по полю epoch. До синхронизации часов оно может быть null. Показания
без свежих данных тоже приходят как null. Историю смотрю на приборе.

Для карточек использую co2_ppm, temperature_c, humidity_pct,
pressure_hpa, illuminance_lux, voc_index, nox_index и distance_mm.

ПРОСМОТР ЧЕРЕЗ PYTHON 3.10+

На компьютере открываю терминал в папке с viewer.py.

Windows

   python -m venv .venv
   .venv\Scripts\python.exe -m pip install -r requirements-viewer.txt
   .venv\Scripts\python.exe viewer.py --host mqtt.example.org --device ABC123

Linux

   python3 -m venv .venv
   .venv/bin/python -m pip install -r requirements-viewer.txt
   .venv/bin/python viewer.py --host mqtt.example.org --device ABC123

Пароль viewer ввожу по запросу. Завершаю просмотр клавишами Ctrl+C.
Для короткой проверки добавляю к команде viewer.py параметр --seconds 30,
для своего центра сертификации добавляю --cafile /path/ca.pem.

При выключении прибора жду offline. После включения проверяю online
и свежую отметку epoch. Убеждаюсь, что viewer может только читать
свои две темы, анонимный доступ отключён и порт 1883 закрыт.

ОБСЛУЖИВАНИЕ

После каждого продления сертификата повторяю шаг 4. Для смены пароля
повторяю нужную команду из шага 3. После изменения сертификата,
паролей или прав доступа применяю изменения без перезапуска брокера.

   sudo docker compose kill -s HUP broker

Смена пароля не закрывает действующие подключения. Для немедленного
отзыва доступа удаляю права учётной записи в runtime/auth/acl
и перезапускаю брокер. Это ненадолго отключит всех клиентов.

   sudo docker compose restart broker

Папку runtime с ключами, хешами паролей и данными храню отдельно
от публичных файлов. Перед обновлением делаю её закрытую копию.
Для локальной проверки запускаю python3 test_offline.py.
Для передачи комплекта без runtime запускаю python3 package_public.py
и использую только dist/nitroid-air-mqtt-server.zip.
