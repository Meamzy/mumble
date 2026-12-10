import { Signaler, token, isToken } from './signaling.mjs';
import { LivePlayer } from './live-player.mjs';
import { captureAudioOptions, prepareVideo, selectCaptureAudio } from './capture.mjs';
import { createDescription, rtcSummary, hasTurn, setupFailure, monitorRelay, videoEncoding, receivedVideo } from './rtc.mjs';

// English source strings are the fallback and also identify messages received from older clients.
const russian = {
  "Screen sharing requires a Mumble connection using TLS 1.2 or newer.": "Для трансляции экрана требуется подключение Mumble по TLS 1.2 или новее.",
  "You need permission to enter this channel to share or watch a screen.": "Для трансляции или просмотра экрана нужно разрешение на вход в этот канал.",
  "Screen sharing is disabled or its server media settings are invalid.": "Трансляция экрана отключена или настройки медиасервера недействительны.",
  "Mumble · Screen share": "Mumble · Демонстрация экрана",
  "Screen sharing": "Демонстрация экрана",
  "Choose a screen or window to share": "Выбрать экран или окно для демонстрации",
  "Share screen": "Поделиться экраном",
  "Stop sharing": "Завершить демонстрацию",
  "Application audio": "Звук приложения",
  "System audio": "Системный звук",
  "Off": "Выкл.",
  "System audio blocked. Video is still sharing.": "Системный звук заблокирован. Трансляция видео продолжается.",
  "Sharing video only. Select a window and enable application audio.": "Транслируется только видео. Выберите окно и включите звук приложения.",
  "This server allows one live share at a time. Wait for the current share to end.": "На сервере может идти только одна трансляция. Дождитесь окончания текущей трансляции.",
  "Finish choosing a share source before watching.": "Завершите выбор источника трансляции, прежде чем начать просмотр.",
  "Stop watching one stream before opening another.": "Завершите просмотр одной трансляции перед открытием другой.",
  "The publisher is not sharing in your channel.": "Этот пользователь не ведёт трансляцию в вашем канале.",
  "This server already has four live screen shares.": "На сервере уже идут четыре трансляции.",
  "This screen share already has eight viewers.": "Эту трансляцию уже смотрят восемь зрителей.",
  "sharing and watching": "трансляция и просмотр",
  "Color theme": "Цветовая тема",
  "Dark": "Тёмная",
  "Lite": "Светлая",
  "System": "Системная",
  "Channel": "Канал",
  "Channel users and screen shares": "Участники канала и их трансляции",
  "User": "Участник",
  "Screen": "Экран",
  "No other users in this channel.": "В канале больше никого нет.",
  "Choose a window or screen": "Выберите окно или экран",
  "Back to Mumble": "Вернуться в Mumble",
  "Starting screen sharing…": "Запуск демонстрации экрана…",
  "Screen shares available": "Доступны трансляции",
  "No one is sharing": "Сейчас никто не делится экраном",
  "Right-click a user marked Live and choose Watch Screen Share.": "Щёлкните правой кнопкой мыши по участнику с отметкой «В эфире» и выберите «Смотреть трансляцию».",
  "Choose Watch next to the screen you want to view.": "Нажмите «Смотреть» рядом с нужной трансляцией.",
  "Join a Mumble channel before sharing your screen.": "Войдите в канал Mumble, чтобы поделиться экраном.",
  "No source was shared.": "Источник для трансляции не выбран.",
  "Watching": "Просмотр",
  "Live screen share": "Трансляция экрана",
  "Double-click for full screen. Right-click or press Shift+F10 for stream volume.": "Двойной щелчок открывает полноэкранный режим. Чтобы изменить громкость трансляции, щёлкните правой кнопкой или нажмите Shift+F10.",
  "Mumble channel roster": "Участники канала Mumble",
  "Stream volume": "Громкость трансляции",
  "Show live video": "Показать трансляцию",
  "Live screen controls": "Управление трансляцией",
  "Stop watching": "Закончить просмотр",
  "Mumble voice": "Голосовая связь Mumble",
  "Mute mic": "Выключить микрофон",
  "Unmute mic": "Включить микрофон",
  "Mute mic in Mumble": "Выключить микрофон в Mumble",
  "Unmute mic in Mumble": "Включить микрофон в Mumble",
  "Deafen": "Отключить звук",
  "Undeafen": "Включить звук",
  "Deafen Mumble voice": "Отключить голосовой звук Mumble",
  "Undeafen Mumble voice": "Включить голосовой звук Mumble",
  "Mute stream": "Выключить звук трансляции",
  "Unmute stream": "Включить звук трансляции",
  "Enable audio": "Включить звук трансляции",
  "No audio": "Без звука",
  "Received audio level": "Уровень звука трансляции",
  "Fill video": "Заполнить экран",
  "Fit video": "Вписать в экран",
  "Show the entire source image": "Показать изображение целиком",
  "Fill the display by cropping the video edges": "Заполнить экран, обрезав края изображения",
  "Full screen": "Во весь экран",
  "Exit full screen": "Выйти из полноэкранного режима",
  "Your screen": "Ваш экран",
  "Not connected": "Нет подключения",
  "Join a Mumble channel to share.": "Войдите в канал Mumble, чтобы поделиться экраном.",
  "Details": "Подробнее",
  "Connection details": "Сведения о подключении",
  "Connection report": "Отчёт о подключении",
  "Copy details": "Копировать сведения",
  "Close": "Закрыть",
  "Audio on": "Со звуком",
  "Video only": "Без звука",
  "Audio": "Звук",
  "Audio blocked": "Звук заблокирован",
  "Audio muted": "Звук выключен",
  "Shared window is minimized": "Окно трансляции свёрнуто",
  "Shared picture is unavailable": "Изображение недоступно",
  "Window minimized": "Окно свёрнуто",
  "Video unavailable": "Видео недоступно",
  "viewer": "зритель",
  "sharer": "ведущий",
  "idle": "ожидание",
  "Copy these details from both clients after a failed connection attempt.": "Если подключиться не удалось, скопируйте эти сведения на обоих клиентах.",
  "{n} people in channel": "Участников в канале: {n}",
  "{n} users": "Участников: {n}",
  "Server relay · 8 max": "Через сервер · до 8 зрителей",
  "{watching} watching · {connecting} connecting · 4 max": "Смотрят: {watching} · подключаются: {connecting} · до 4 зрителей",
  "Cancel": "Отмена",
  "Ready": "Готов",
  "Ready.": "Готово.",
  "Not sharing": "Без трансляции",
  "Watch": "Смотреть",
  "Connecting…": "Подключение…",
  "Watch {name}'s screen": "Смотреть трансляцию участника {name}",
  "You": "Вы",
  "Talking": "Говорит",
  "Whispering": "Шепчет",
  "Shouting": "Кричит",
  "Talking while muted": "Говорит с выключенным микрофоном",
  "Sharing a screen": "Демонстрирует экран",
  "Live": "В эфире",
  "{fps} fps": "{fps} кадр/с",
  "The Mumble server did not answer the media request.": "Сервер Mumble не ответил на запрос трансляции.",
  "video/vp8 is unavailable.": "Видеокодек VP8 недоступен.",
  "audio/opus is unavailable.": "Аудиокодек Opus недоступен.",
  "The selected source did not provide live video.": "Выбранный источник не передаёт видео.",
  "Screen sharing stopped.": "Демонстрация экрана завершена.",
  "The capture stopped producing video.": "Захват видео остановился.",
  "Audio capture ended. Video is still sharing.": "Захват звука завершён. Трансляция видео продолжается.",
  "Connecting to the server relay…": "Подключение к ретранслятору сервера…",
  "Sharing video only. Select an audio-capable source and enable audio in the capture picker.": "Передаётся только видео. Выберите источник со звуком и включите звук в окне выбора.",
  "Sharing through the Mumble server.": "Трансляция идёт через сервер Mumble.",
  "Share interrupted. Reconnecting to the server relay…": "Трансляция прервана. Повторное подключение к ретранслятору…",
  "The screen share could not reach the server media port.": "Не удалось подключиться к медиапорту сервера.",
  "Sharing video only. The selected source did not provide audio; choose a source with audio enabled.": "Передаётся только видео. Чтобы передавать звук, выберите источник со включённым звуком.",
  "Sharing your screen.": "Вы демонстрируете экран.",
  "Screen sharing cancelled.": "Демонстрация экрана отменена.",
  "The screen share ended.": "Трансляция завершена.",
  "Stop sharing before watching another screen.": "Завершите свою трансляцию, чтобы смотреть чужую.",
  "Sending screen request…": "Отправка запроса на просмотр…",
  "Connected": "Подключено",
  "Waiting for video…": "Ожидание видео…",
  "Connected to the server relay.": "Подключено к ретранслятору сервера.",
  "Reconnecting to the server relay…": "Повторное подключение к ретранслятору…",
  "The server media connection failed. Check that the server media UDP port is reachable.": "Не удалось подключиться к медиасерверу. Проверьте доступность его UDP-порта.",
  "Request received; waiting for the sharer…": "Запрос получен. Ожидание ответа ведущего…",
  "The screen request could not be delivered through Mumble.": "Не удалось передать запрос на просмотр через Mumble.",
  "Four people are already watching.": "Трансляцию уже смотрят четыре человека.",
  "Preparing offer": "Подготовка предложения о подключении",
  "A viewer requested your screen. Preparing the connection…": "Зритель запросил просмотр. Подготовка соединения…",
  "Gathering network addresses": "Сбор сетевых адресов",
  "Sending offer": "Отправка предложения о подключении",
  "Sending the connection offer through Mumble…": "Отправка предложения о подключении через Mumble…",
  "Waiting for answer": "Ожидание ответа",
  "Offer received by viewer. Waiting for the reply…": "Зритель получил предложение о подключении. Ожидание ответа…",
  "The sharer could not prepare the connection.": "Ведущему не удалось подготовить соединение.",
  "Share unavailable.": "Трансляция недоступна.",
  "Offer received; gathering network addresses…": "Предложение о подключении получено. Сбор сетевых адресов…",
  "Receiving screen.": "Трансляция идёт.",
  "Reconnecting…": "Повторное подключение…",
  "Screen connection interrupted.": "Связь с трансляцией прервана.",
  "Sending connection reply…": "Отправка ответа на запрос подключения…",
  "Messages exchanged; checking the network path…": "Обмен сообщениями завершён. Проверка сетевого соединения…",
  "Press Ctrl+C to copy the selected report.": "Нажмите Ctrl+C, чтобы скопировать выделенный отчёт.",
  "Open screen sharing from Mumble.": "Откройте демонстрацию экрана из Mumble.",
  "Signalling message exceeds limit": "Служебное сообщение превышает допустимый размер",
  "Too many signalling fragments": "Слишком много фрагментов служебного сообщения",
  "Signalling queue full": "Очередь служебных сообщений заполнена",
  "Too many pending connections": "Слишком много ожидающих подключений",
  "Channel changed": "Канал изменён",
  "Peer left the channel": "Участник покинул канал",
  "Connection setup timed out; the server may limit plugin messages.": "Истекло время подключения. Возможно, сервер ограничивает сообщения модулей.",
  "Screen sharing stopped": "Демонстрация экрана завершена",
  "Connection closed": "Соединение закрыто",
  "No network addresses were gathered. Check the client firewall and STUN/TURN access.": "Не удалось получить сетевые адреса. Проверьте настройки брандмауэра и доступ к STUN/TURN.",
  "gathering deadline; using collected candidates": "Время сбора истекло. Используются полученные сетевые адреса.",
  "gathering network addresses": "Идёт сбор сетевых адресов",
  "The screen request was not acknowledged through Mumble. Check that the sharer is still connected with the plugin enabled.": "Не получено подтверждение запроса через Mumble. Проверьте, что ведущий подключён и у него включён модуль.",
  "The sharer acknowledged the request but has not sent a connection offer. Check the sharer’s plugin for an error.": "Ведущий подтвердил запрос, но не прислал предложение о подключении. Проверьте, нет ли ошибки у ведущего.",
  "The screen request was not acknowledged through Mumble. Check that the sharer is still connected.": "Не получено подтверждение запроса через Mumble. Проверьте, что ведущий подключён.",
  "The sharer acknowledged the request but has not sent a connection offer. Check the connection details on both clients.": "Ведущий подтвердил запрос, но не прислал предложение о подключении. Проверьте сведения о подключении на обоих клиентах.",
  "Connection setup did not finish through Mumble. Check the connection details on both clients.": "Не удалось завершить подключение через Mumble. Проверьте сведения о подключении на обоих клиентах.",
  "No video path connected. Check the configured TURN service, credentials and client network access.": "Не удалось соединиться для передачи видео. Проверьте сервер TURN, учётные данные и доступ к сети.",
  "The connection messages were exchanged, but no direct video path connected. These networks may require a separate TURN relay; the Mumble server can stay unchanged.": "Клиенты обменялись сообщениями, но не смогли установить прямое соединение для видео. Для этих сетей может потребоваться отдельный ретранслятор TURN. Сервер Mumble менять не нужно.",
  "This source is too wide or tall for the required video size. Choose a window or display with a less extreme aspect ratio.": "Источник слишком широкий или высокий для выбранного разрешения. Выберите окно или экран с другим соотношением сторон.",
  "Capture was cancelled.": "Захват отменён.",
  "Invalid capture size.": "Недопустимый размер кадра.",
  "Update the Microsoft Edge WebView2 Runtime to share a window or display at this video size.": "Чтобы передавать окно или экран в этом разрешении, обновите среду выполнения Microsoft Edge WebView2.",
  "Could not verify the capture source. Choose the window or display again.": "Не удалось определить источник захвата. Выберите окно или экран ещё раз.",
  "Could not identify the window’s client area. Choose the window again, or select its entire screen in the picker.": "Не удалось определить рабочую область окна. Выберите окно ещё раз или выберите весь его экран в диалоге захвата.",
  "No video frames arrived. Keep the source visible and choose the display again.": "Источник не передал ни одного кадра. Сделайте его видимым и выберите экран ещё раз.",
  "Mumble could not send screen-share signalling. Check client/server plugin-data support.": "Mumble не удалось передать служебное сообщение трансляции. Проверьте поддержку сообщений модулей в клиенте и на сервере.",
  "Could not send the media offer through Mumble.": "Не удалось передать предложение о подключении через Mumble.",
  "Screen sharing is restarting...": "Демонстрация экрана перезапускается…",
  "Screen sharing stopped. Reopen the pane to retry.": "Демонстрация экрана остановлена. Откройте панель ещё раз.",
  "Could not create WebView2. Update the Microsoft Edge WebView2 Runtime and restart Mumble.": "Не удалось запустить WebView2. Обновите среду выполнения Microsoft Edge WebView2 и перезапустите Mumble.",
  "Could not create the screen sharing browser.": "Не удалось запустить окно демонстрации экрана.",
  "The screen sharing page could not load. Restart Mumble and check that WebView2 child processes are allowed by your sandbox or security software.": "Не удалось загрузить панель демонстрации. Перезапустите Mumble и проверьте, разрешён ли запуск дочерних процессов WebView2 в песочнице или защитном ПО.",
  "Screen sharing restarted. You can share or watch again.": "Демонстрация экрана перезапущена. Можно снова начать трансляцию или просмотр.",
  "Could not open screen sharing. Reopen the pane to retry.": "Не удалось открыть демонстрацию экрана. Откройте панель ещё раз.",
  "WebView2 could not start. Restart Mumble after updating the runtime.": "Не удалось запустить WebView2. Обновите среду выполнения и перезапустите Mumble.",
  "Cannot locate local application data for WebView2.": "Не удалось найти папку локальных данных WebView2.",
  "Microsoft Edge WebView2 Runtime is required. Install or update it, then restart Mumble.": "Требуется среда выполнения Microsoft Edge WebView2. Установите или обновите её, затем перезапустите Mumble.",
  "Could not initialize WebView2. Install the Microsoft Edge WebView2 Runtime.": "Не удалось инициализировать WebView2. Установите среду выполнения Microsoft Edge WebView2.",
  "Screen sharing did not open. Click Share Screen in Mumble to retry.": "Не удалось открыть демонстрацию. Нажмите «Поделиться экраном» в Mumble ещё раз.",
  "The screen sharing plugin encountered an error. Close this window and reopen it from the tray.": "Ошибка модуля демонстрации экрана. Закройте окно и откройте его снова через значок в области уведомлений.",
  "The server could not prepare its media connection.": "Серверу не удалось подготовить соединение для трансляции.",
  "The server refused this share. Check the channel, viewer count and media port.": "Сервер отклонил трансляцию. Проверьте канал, число зрителей и медиапорт.",
  "Screen sharing is disabled or its server media endpoint is invalid.": "Трансляции отключены или медиаадрес сервера настроен неправильно.",
  "You need permission to speak in this channel to share your screen.": "Чтобы поделиться экраном, нужно право говорить в этом канале.",
  "Video limits": "Параметры видео",
  "Resolution": "Разрешение",
  "Frame rate": "Частота кадров",
  "Maximum video size. The source keeps its aspect ratio.": "Максимальный размер видео. Пропорции источника сохраняются.",
  "Maximum frames per second. The actual frame rate may be lower.": "Максимальная частота кадров. Фактическая частота может быть ниже.",
  "24 fps": "24 кадр/с",
  "30 fps": "30 кадр/с",
  "60 fps": "60 кадр/с",
  "Choose a window and enable application audio in the picker.": "Выберите окно и включите звук приложения.",
  "System audio includes Mumble and other apps.": "В системный звук входят голоса Mumble и звук других приложений."
};

const $ = id => document.getElementById(id);
let language = 'en';
function t(source, values) {
  const message = language === 'ru' && Object.hasOwn(russian, source) ? russian[source] : source;
  return values ? message.replace(/\{(\w+)\}/g, (token, key) => Object.hasOwn(values, key) ? String(values[key]) : token) : message;
}
function translatedError(source) {
  if (!source || language === 'en') return source;
  // Peers on older builds send their own reason after a standard English prefix.
  for (const prefix of ['The screen request could not be delivered through Mumble.', 'The sharer could not prepare the connection.']) {
    if (source.startsWith(prefix + ' ')) return t(prefix) + ' ' + t(source.slice(prefix.length + 1));
  }
  return t(source);
}
// Record only original markup, before channel names or messages arrive. Translating text nodes
// individually keeps icons, input elements, their listeners and keyboard focus intact.
function localizedView(root) {
  const text = [];
  const walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT);
  while (walker.nextNode()) {
    const node = walker.currentNode;
    const source = node.data.trim();
    if (Object.hasOwn(russian, source)) text.push({ node, source });
  }
  const attributes = [];
  for (const element of root.querySelectorAll('[title], [aria-label]')) {
    for (const attribute of ['title', 'aria-label']) {
      const source = element.getAttribute(attribute);
      if (source && Object.hasOwn(russian, source)) attributes.push({ element, attribute, source });
    }
  }
  return () => {
    for (const { node, source } of text) if (node.isConnected) node.data = t(source);
    for (const { element, attribute, source } of attributes) element.setAttribute(attribute, t(source));
  };
}
const localizePage = localizedView(document.documentElement);
function applyLocale(locale) {
  const next = /^ru(?:$|[-_])/i.test(typeof locale === 'string' ? locale.trim() : '') ? 'ru' : 'en';
  if (next === language) return;
  language = next;
  document.documentElement.lang = next;
  localizePage();
  status(statusMessage);
  for (const entry of watches.values()) {
    entry.localize();
    watchStatus(entry, entry.statusText, entry.statusMedia);
  }
  refreshDetails();
}
const bridge = window.chrome?.webview;
let context = { epoch: '', connected: false, peers: [], rtcConfig: {} };
let stream = null, shareSession = '', capturePending = false;
const watches = new Map();
let fullscreenWatch = null, fullscreenRequestId = null;
const maxWatchStreams = 4;
let relayMaxStreams = 1, relayCapabilityId = null;
let nativePickerHost = null;
let shareSourceState = '';
let captureLifetime = null, relayLive = false;
const outgoing = new Map(), presence = new Map();
const recentOutgoing = [];
let lastConnection = null;
let relayPublisher = null;
const relayRequests = new Map();
const geometryRequests = new Map();
const senderUpdates = new WeakMap();
const capturePreferencesKey = 'mumble-screenshare.capture';
let captureSource = null;
let captureAudio = null;
let displayTrack = null;
let preparedVideo = null;
let lastLiveUsers = '';
let statusMessage = $('status').textContent;
function status(text) {
  statusMessage = text;
  $('status').textContent = translatedError(text);
}
function watchStatus(entry, text, media = null) {
  entry.statusText = text;
  entry.statusMedia = media;
  const reconnect = entry.elements['reconnect-status'];
  const notice = text === 'Reconnecting…' || text === 'Reconnecting to the server relay…' ? t(text) : '';
  if (reconnect.textContent !== notice) reconnect.textContent = notice;
  const parts = [t(text)];
  if (media?.width && media.height) parts.push(`${media.width} × ${media.height}`);
  if (media && media.fps !== null) parts.push(t('{fps} fps', { fps: media.fps }));
  entry.elements['watch-status'].textContent = parts.join(' · ');
}
const report = e => status(e.message || String(e));
const post = message => bridge?.postMessage(message);
function presentScreenShare(visible) {
  if (context.nativePane) post({ type: 'paneVisibility', epoch: context.epoch, visible });
}
function captureLimits() {
  const height = Number($('resolution').value);
  const fps = Number($('framerate').value);
  return {
    height: [480, 720, 1080, 1440].includes(height) ? height : 1080,
    fps: [24, 30, 60].includes(fps) ? fps : 30
  };
}
try {
  const saved = JSON.parse(localStorage.getItem(capturePreferencesKey));
  if ([480, 720, 1080, 1440].includes(saved?.height)) $('resolution').value = String(saved.height);
  if ([24, 30, 60].includes(saved?.fps)) $('framerate').value = String(saved.fps);
  if (saved?.audio === 'off' || saved?.audio === false) $('sound').value = 'off';
} catch { /* The built-in defaults work without stored preferences. */ }
function persistCapturePreferences() {
  // The native toolbar can open the picker without showing this page's audio setting.
  const audio = $('sound').value === 'off' ? 'off' : 'application';
  try { localStorage.setItem(capturePreferencesKey, JSON.stringify({ ...captureLimits(), audio })); }
  catch { /* An optional preference. */ }
}
function configureVideoSender(sender, relay) {
  const last = senderUpdates.get(sender) ?? Promise.resolve();
  const update = last.then(async () => {
    if (sender.track?.readyState !== 'live') return;
    const parameters = sender.getParameters();
    if (!parameters.encodings?.length) return;
    const { height, fps } = captureLimits();
    Object.assign(parameters.encodings[0], videoEncoding(height, relay, fps));
    if (relay) parameters.degradationPreference = 'maintain-resolution';
    await sender.setParameters(parameters);
  }).catch(() => { /* The peer may have closed while its settings were queued. */ });
  senderUpdates.set(sender, update);
}
function configureVideoSource(track) {
  const { height, fps } = captureLimits();
  const constraints = { frameRate: { ideal: fps, max: fps } };
  if (!preparedVideo) {
    constraints.width = { max: Math.round(height * 8 / 9) * 2 };
    constraints.height = { max: height };
  }
  void track.applyConstraints(constraints).catch(() => { /* The prepared video and sender still enforce the cap. */ });
}
function updateCaptureLimits() {
  persistCapturePreferences();
  preparedVideo?.setLimits(captureLimits());
  if (displayTrack) configureVideoSource(displayTrack);
  const peers = relayPublisher ? [relayPublisher] : [...outgoing.values()].map(viewer => viewer.pc);
  for (const pc of peers) for (const sender of pc.getSenders()) {
    if (sender.track?.kind === 'video') configureVideoSender(sender, pc === relayPublisher);
  }
}
const signaler = new Signaler({
  acceptMessages: () => !context.serverRelay,
  transmit: (recipient, packet) => post({ type: 'signal', epoch: context.epoch, recipient, packet }),
  message: handleSignal,
  presence: (id, session, sourceState) => {
    presence.set(id, { session, sourceState, at: Date.now() });
    const watched = watches.get(id);
    if (watched && watched.session !== session) unwatch(watched, context.serverRelay);
    render();
  },
  error: report
});
const send = (id, message) => signaler.send(id, message).catch(report);
function announceShare() {
  signaler.announce(!context.serverRelay || relayLive ? shareSession : '', shareSourceState);
}
function watchedSourceState(entry) {
  if (!entry) return '';
  const info = presence.get(entry.peer);
  return info?.session === entry.session ? info.sourceState : '';
}
const userRows = new Map();
const systemTheme = matchMedia('(prefers-color-scheme: dark)');
function applyTheme() {
  if (context.nativePane) {
    document.documentElement.dataset.theme = context.nativeDark ? 'dark' : 'lite';
    return;
  }
  const choice = $('theme').value;
  document.documentElement.dataset.theme = choice === 'system' ? (systemTheme.matches ? 'dark' : 'lite') : choice;
}
try {
  const savedTheme = localStorage.getItem('mumble-screenshare.theme');
  if (['dark', 'lite', 'system'].includes(savedTheme)) $('theme').value = savedTheme;
} catch { /* A theme preference is optional when storage is unavailable. */ }
applyTheme();
$('theme').addEventListener('change', () => {
  applyTheme();
  try { localStorage.setItem('mumble-screenshare.theme', $('theme').value); } catch { /* Keep the in-session choice. */ }
});
systemTheme.addEventListener('change', () => { if ($('theme').value === 'system') applyTheme(); });
function setWatchFullscreen(entry, enabled) {
  if (enabled) {
    if (fullscreenWatch && fullscreenWatch !== entry) return;
    fullscreenWatch = entry;
  } else if (fullscreenWatch !== entry) return;
  fullscreenRequestId = token();
  post({ type: 'fullscreen', epoch: context.epoch, id: fullscreenRequestId, enabled });
  if (!enabled) {
    fullscreenWatch = null;
    entry.player.setHostFullscreen(false);
    updateVoiceOverlay();
  }
}

function createWatchPanel(entry) {
  const panel = $('watch-template').content.firstElementChild.cloneNode(true);
  panel.dataset.publisher = String(entry.peer);
  const elements = Object.fromEntries([...panel.querySelectorAll('[id]')].map(element => [element.id, element]));
  const startMuted = watches.size > 0;
  for (const [part, element] of Object.entries(elements)) {
    element.dataset.part = part;
    if (startMuted) element.id = part + '-' + entry.peer;
  }
  for (const attribute of ['aria-labelledby', 'aria-describedby', 'aria-controls', 'for']) {
    for (const element of [panel, ...panel.querySelectorAll('[' + attribute + ']')]) {
      const value = element.getAttribute(attribute);
      if (value) element.setAttribute(attribute, value.split(' ').map(id => elements[id]?.id || id).join(' '));
    }
  }
  entry.elements = elements;
  entry.localize = localizedView(panel);
  const label = control => t('{control} ({name})', { control, name: elements['watch-title'].textContent });
  entry.label = label;
  entry.player = new LivePlayer({
    video: elements.remote, section: panel, mute: elements.mute,
    volume: elements.volume, audio: elements['remote-audio'], level: elements['audio-level'], fullscreen: elements.fullscreen,
    volumeMenu: elements['volume-menu'], menuVolume: elements['menu-volume'], volumeValue: elements['volume-value'],
    enableVideo: elements['enable-video'], translate: t, label, startMuted, report,
    requestHostFullscreen: enabled => setWatchFullscreen(entry, enabled)
  });
  elements.unwatch.addEventListener('click', () => {
    unwatch(entry);
    status(stream ? 'Sharing your screen.' : watches.size ? 'Receiving screen.' : 'Ready.');
  });
  elements.fill.addEventListener('click', () => {
    panel.classList.toggle('fill-video');
    renderFill(entry);
  });
  $('watch-cards').append(panel);
  entry.localize();
}

function placeVoiceControls(fullscreen) {
  const first = watches.size === 1 ? watches.values().next().value : null;
  const entry = fullscreen ?? first;
  const controls = $('voice-controls');
  const stop = entry?.elements.unwatch.parentElement;
  const target = stop?.parentElement ?? $('watch-section');
  if (controls.parentElement !== target) {
    if (stop) stop.after(controls);
    else target.append(controls);
  }
}

function captureAudioState() {
  const sound = stream?.getAudioTracks().some(track => track.readyState === 'live');
  const source = captureAudio?.published;
  $('capture-audio').textContent = t(!sound ? 'Video only' :
    source === 'application' ? 'Application audio' : source === 'system' ? 'System audio' : 'Audio on');
}
function connectionPhase(entry, phase) {
  entry.phase = entry.pc?.connectionState === 'connected' ? 'Live' : phase;
  if (watches.get(entry.peer) === entry && entry.pc?.connectionState !== 'connected') {
    watchStatus(entry, phase);
    status(phase);
  }
}
function viewerDetails(entry) {
  return { phase: t(entry.phase), requestAcknowledged: !!entry.requestAcknowledged,
    answerAcknowledged: !!entry.answerAcknowledged, network: entry.snapshot || rtcSummary(entry.pc),
    media: entry.media || null, note: t(entry.note) || null, result: translatedError(entry.result) || null };
}
function connectionDetails() {
  const viewers = [...watches.values()].map(viewerDetails);
  return {
    build: '0.9.12', role: t(watches.size ? (stream ? 'sharing and watching' : 'viewer') : stream ? 'sharer' : 'idle'),
    serverStreamLimit: relayMaxStreams,
    captureAudio,
    turnConfigured: hasTurn(context.rtcConfig), icePolicy: context.rtcConfig?.iceTransportPolicy || 'all',
    viewer: viewers[0] ?? (lastConnection ? viewerDetails(lastConnection) : null),
    viewers,
    outgoing: [...outgoing.values()].map(item => ({ phase: t(item.phase), network: rtcSummary(item.pc) })),
    recentOutgoing: recentOutgoing.map(item => ({ ...item, phase: t(item.phase), note: t(item.note), result: translatedError(item.result) })),
    signaling: { queuedPackets: signaler.queue.length, awaitingAcknowledgment: signaler.pending.size, incomingMessages: signaler.assemblies.size }
  };
}
function refreshDetails() {
  $('connection-report').value = JSON.stringify(connectionDetails(), null, 2);
  $('connection-advice').textContent = translatedError(lastConnection?.result
    || 'Copy these details from both clients after a failed connection attempt.');
}

function render() {
  document.documentElement.classList.toggle('native-pane', context.nativePane === true);
  document.documentElement.classList.toggle('watching', watches.size > 0);
  document.documentElement.classList.toggle('multi-stream', relayMaxStreams > 1);
  document.documentElement.classList.toggle('sharing', stream !== null);
  $('source-picker').hidden = !nativePickerHost;
  $('picker-status').textContent = t(captureSource ? 'Starting screen sharing…' : 'Choose a window or screen');
  $('leave-picker').hidden = nativePickerHost?.canCancel !== true || !!captureSource || !!stream || watches.size > 0;
  const liveShares = context.connected && context.peers.some(peer => liveSession(peer.id));
  $('idle-title').textContent = t(capturePending ? (captureSource ? 'Starting screen sharing…' : 'Choose a window or screen')
    : !context.connected ? 'Not connected' : liveShares ? 'Screen shares available' : 'No one is sharing');
  $('idle-help').hidden = !liveShares || capturePending;
  $('idle-help').textContent = t(context.nativePane
    ? 'Right-click a user marked Live and choose Watch Screen Share.'
    : 'Choose Watch next to the screen you want to view.');
  for (const [id, active, on, off] of [
    ['voice-mute', context.voiceMuted, 'Unmute mic', 'Mute mic'],
    ['voice-deafen', context.voiceDeafened, 'Undeafen', 'Deafen']
  ]) {
    const button = $(id);
    button.hidden = !context.nativePane;
    button.disabled = !context.connected;
    const label = active ? on : off;
    button.querySelector('span').textContent = t(label);
    button.setAttribute('aria-label', t(label));
    button.title = t(id === 'voice-mute' ? label + ' in Mumble' : label + ' Mumble voice');
    button.setAttribute('aria-pressed', String(!!active));
  }
  updateVoiceOverlay();
  if (context.nativePane && context.connected) {
    const users = context.peers.filter(peer => liveSession(peer.id)).map(peer => peer.id);
    if (shareSession && (!context.serverRelay || relayLive)) users.push(context.localUser);
    const key = `${context.epoch}:${users.join(',')}`;
    if (key !== lastLiveUsers) {
      lastLiveUsers = key;
      post({ type: 'liveUsers', epoch: context.epoch, users });
    }
  }
  $('connection').textContent = context.connected ? t('{n} people in channel', { n: context.peers.length + 1 }) : t('Not connected');
  $('connection-light').classList.toggle('connected', context.connected);
  $('peer-count').textContent = context.connected ? t('{n} users', { n: context.peers.length + 1 }) : '';
  $('share').disabled = !context.connected || !!stream || capturePending;
  $('share').hidden = !!stream;
  $('stop').hidden = !stream;
  $('resolution').disabled = capturePending && !stream;
  $('framerate').disabled = capturePending && !stream;
  $('sound').disabled = !!stream || capturePending;
  const audioMode = $('sound').value;
  $('audio-note').hidden = !context.connected || audioMode === 'off' || !!stream || capturePending
    || (watches.size > 0 && audioMode !== 'system');
  $('audio-note').textContent = t(audioMode === 'system' ? 'System audio includes Mumble and other apps.' :
    'Choose a window and enable application audio in the picker.');
  $('preview-section').hidden = !stream;
  const connectedViewers = [...outgoing.values()].filter(x => x.pc.connectionState === 'connected').length;
  $('viewers').textContent = context.serverRelay ? t('Server relay · 8 max')
    : t('{watching} watching · {connecting} connecting · 4 max', { watching: connectedViewers, connecting: outgoing.size - connectedViewers });
  $('watch-section').hidden = watches.size === 0;
  $('watch-cards').classList.toggle('multi-view', watches.size > 1);
  $('idle-pane').hidden = !!stream || watches.size > 0;
  $('workspace').classList.toggle('both', !!stream && watches.size > 0);
  for (const entry of watches.values()) {
    const { elements, player, peer } = entry;
    elements['watch-title'].textContent = context.peers.find(person => person.id === peer)?.name || t('Watching');
    player.setSourceSuspended(watchedSourceState(entry));
    const stopLabel = t(entry.pc?.connectionState === 'connected' ? 'Stop watching' : 'Cancel');
    elements.unwatch.querySelector('span').textContent = stopLabel;
    elements.unwatch.setAttribute('aria-label', entry.label(stopLabel));
    elements.unwatch.title = stopLabel;
    elements.volume.setAttribute('aria-label', entry.label(t('Stream volume')));
    player.hostFullscreenAvailable = context.nativeFullscreen === true;
    renderFill(entry);
    player.sync();
  }
  captureAudioState();
  $('empty').hidden = !context.connected || context.peers.length !== 0;
  for (const [id, row] of userRows) if (!context.peers.some(peer => peer.id === id)) {
    row.remove(); userRows.delete(id);
  }
  context.peers.forEach((peer, index) => {
    const info = presence.get(peer.id);
    const available = info && info.session && Date.now() - info.at < 60000;
    let row = userRows.get(peer.id);
    if (!row) {
      row = document.createElement('tr'); row.className = 'person';
      row.dataset.peer = String(peer.id);
      row.innerHTML = '<td><span class="user-name"><svg viewBox="0 0 16 18" aria-hidden="true"><circle cx="8" cy="5" r="3"/><path d="M2 17v-2a6 6 0 0 1 12 0v2"/></svg><strong></strong></span></td><td><span class="screen-state"></span><button hidden>Watch</button></td>';
      userRows.set(peer.id, row);
    }
    const name = row.querySelector('strong'); name.textContent = peer.name; name.title = peer.name;
    const detail = row.querySelector('.screen-state');
    detail.textContent = t('Not sharing');
    detail.hidden = !!available;
    const button = row.querySelector('button');
    button.hidden = !available;
    const watched = watches.get(peer.id);
    button.textContent = t(watched ? (watched.pc?.connectionState === 'connected' ? 'Watching' : 'Connecting…') : 'Watch');
    button.title = t("Watch {name}'s screen", { name: peer.name });
    button.onclick = () => { if (available) void watch(peer.id, info.session).catch(report); };
    row.classList.toggle('watching', !!watched);
    if ($('people').children[index] !== row) $('people').insertBefore(row, $('people').children[index] || null);
  });
}

function liveSession(peer) {
  const info = presence.get(peer);
  return info && Date.now() - info.at < 60000 ? info.session : '';
}

const talkingIcons = ['', 'talking_on.svg', 'talking_whisper.svg', 'talking_alt.svg', 'talking_muted.svg'];
const talkingStates = ['passive', 'talking', 'whispering', 'shouting', 'muted'];
const talkingLabels = ['', 'Talking', 'Whispering', 'Shouting', 'Talking while muted'];
let lastOverlay = '';
let currentOverlay = null;
function updateVoiceOverlay() {
  const fullscreen = [...watches.values()].find(entry => entry.player.isFullscreen());
  for (const entry of watches.values()) entry.player.section.inert = !!fullscreen && entry !== fullscreen;
  placeVoiceControls(fullscreen);
  const overlay = fullscreen?.elements['voice-overlay'];
  if (overlay !== currentOverlay) {
    currentOverlay?.replaceChildren();
    currentOverlay = overlay;
    lastOverlay = '';
  }
  if (!overlay) return;
  const people = [{ id: context.localUser, name: t('You') }, ...context.peers].map(person => ({
    ...person, voice: context.speakers?.[person.id] ?? 0, sharing: person.id === context.localUser
      ? !!shareSession && (!context.serverRelay || relayLive)
      : person.id === fullscreen.peer || !!liveSession(person.id)
  }));
  people.sort((a, b) => Number(b.id === fullscreen.peer) - Number(a.id === fullscreen.peer)
    || a.name.localeCompare(b.name, language) || a.id - b.id);
  const key = JSON.stringify(people);
  if (key === lastOverlay) return;
  lastOverlay = key;
  const entries = people.map(person => {
    const entry = document.createElement('li');
    entry.dataset.peer = String(person.id);
    entry.dataset.voice = talkingStates[person.voice] ?? 'passive';
    const activity = document.createElement('span');
    activity.className = 'overlay-activity';
    if (talkingIcons[person.voice]) {
      const icon = document.createElement('img');
      icon.src = talkingIcons[person.voice];
      icon.alt = t(talkingLabels[person.voice]);
      activity.append(icon);
    }
    const name = document.createElement('span');
    name.className = 'overlay-name';
    name.textContent = person.name;
    name.title = person.name;
    entry.append(activity, name);
    if (person.sharing) {
      const icon = document.createElement('span');
      icon.className = 'overlay-sharing';
      icon.setAttribute('role', 'img');
      icon.setAttribute('aria-label', t('Sharing a screen'));
      entry.append(icon);
    }
    return entry;
  });
  const scrollTop = overlay.scrollTop;
  overlay.replaceChildren(...entries);
  overlay.scrollTop = scrollTop;
}
document.addEventListener('fullscreenchange', updateVoiceOverlay);

function closeOutgoing(id) {
  const entry = outgoing.get(id);
  if (!entry) return;
  recentOutgoing.push({ phase: entry.phase, network: rtcSummary(entry.pc), note: entry.note || null, result: entry.result || null });
  if (recentOutgoing.length > 4) recentOutgoing.shift();
  clearTimeout(entry.timeout); outgoing.delete(id); entry.pc.close(); render();
}
function stopLocal(announce = true, hidePane = true) {
  const session = shareSession;
  captureLifetime?.abort();
  captureLifetime = null;
  capturePending = false;
  relayLive = false;
  shareSession = '';
  shareSourceState = '';
  const previous = stream; stream = null;
  const source = captureSource; captureSource = null;
  displayTrack = null;
  preparedVideo?.close();
  preparedVideo = null;
  if (relayPublisher) {
    relayPublisher.close(); relayPublisher = null;
    if (announce) stopRelay('publish');
  }
  previous?.getTracks().forEach(t => t.stop());
  if (source !== previous) source?.getTracks().forEach(t => t.stop());
  $('preview').srcObject = null;
  for (const id of [...outgoing.keys()]) {
    closeOutgoing(id);
    if (announce) void send(id, { type: 'bye', session });
  }
  if (session && announce && context.connected) signaler.announce('');
  if (hidePane && previous && !watches.size) presentScreenShare(false);
  render();
}
function unwatch(entry, notify = true, hidePane = true) {
  if (!entry || watches.get(entry.peer) !== entry) return;
  watches.delete(entry.peer);
  const { player } = entry;
  const restoreFocus = player.section.contains(document.activeElement);
  lastConnection = { phase: entry.phase, media: entry.media, requestAcknowledged: entry.requestAcknowledged,
    answerAcknowledged: entry.answerAcknowledged, note: entry.note, result: entry.result, snapshot: rtcSummary(entry.pc) };
  entry.lifetime.abort();
  clearTimeout(entry.timeout);
  entry.pc?.close();
  if (notify && entry.relay) stopRelay('watch', entry.peer);
  else if (notify) void send(entry.peer, { type: 'leave', session: entry.session });
  if (fullscreenWatch === entry) setWatchFullscreen(entry, false);
  if (player.section.contains($('voice-controls'))) $('watch-section').append($('voice-controls'));
  player.dispose();
  player.section.remove();
  if (hidePane && !stream && !watches.size && !capturePending && !nativePickerHost) presentScreenShare(false);
  render();
  if (restoreFocus && !nativePickerHost) {
    const next = fullscreenWatch ?? watches.values().next().value;
    if (next) {
      next.player.section.scrollIntoView({ block: 'nearest' });
      next.player.video.focus({ preventScroll: true });
    } else if (stream) $('stop').focus({ preventScroll: true });
  }
}
function stopAll() {
  stopLocal(false);
  for (const entry of watches.values()) unwatch(entry, false, false);
  signaler.reset();
  presence.clear();
}

function stopRelay(role, publisher) {
  const body = { id: token(), mode: 'stop' };
  if (relayMaxStreams > 1) {
    body.role = role;
    if (role === 'watch') body.publisher = publisher;
  }
  post({ type: 'relay', epoch: context.epoch, body });
}
async function negotiateRelay(pc, signal, mode, publisher) {
  const description = await createDescription(pc, true, { timeoutMs: 4000, signal });
  signal.throwIfAborted();
  const id = token();
  let cancel, timer;
  const pending = new Promise((resolve, reject) => {
    cancel = () => reject(signal.reason);
    signal.addEventListener('abort', cancel, { once: true });
    timer = setTimeout(() => reject(new Error('The Mumble server did not answer the media request.')), 12000);
    relayRequests.set(id, { resolve, reject });
    post({ type: 'relay', epoch: context.epoch, body: { id, mode, publisher, sdp: description.sdp } });
  });
  let answer;
  try { answer = await pending; }
  finally {
    clearTimeout(timer);
    signal.removeEventListener('abort', cancel);
    relayRequests.delete(id);
  }
  signal.throwIfAborted();
  await pc.setRemoteDescription(answer);
}
function relayMedia(pc, track, direction, kind, mimeType, sendEncodings) {
  const transceiver = pc.addTransceiver(track, { direction, sendEncodings });
  const codecs = RTCRtpSender.getCapabilities(kind).codecs.filter(codec => codec.mimeType.toLowerCase() === mimeType);
  if (!codecs.length) throw new Error(`${mimeType} is unavailable.`);
  transceiver.setCodecPreferences(codecs);
  return transceiver;
}

function getWindowGeometry(label, signal) {
  if (signal.aborted || !/^window:[1-9]\d{0,19}:0$/.test(label)) return Promise.resolve(null);
  return new Promise(resolve => {
    const id = token();
    const finish = geometry => {
      clearTimeout(timer);
      signal.removeEventListener('abort', abort);
      geometryRequests.delete(id);
      resolve(geometry);
    };
    const abort = () => finish(null);
    const timer = setTimeout(abort, 700);
    signal.addEventListener('abort', abort, { once: true });
    geometryRequests.set(id, finish);
    post({ type: 'captureGeometry', id, label });
  });
}

async function startShare(onPickerResult) {
  if (stream || capturePending) {
    onPickerResult?.('closed');
    return;
  }
  if (context.serverRelay && relayMaxStreams === 1 && watches.size) {
    status('This server allows one live share at a time. Wait for the current share to end.');
    onPickerResult?.('closed');
    return;
  }
  if (!context.connected) {
    status('Join a Mumble channel before sharing your screen.');
    onPickerResult?.('failed');
    return;
  }
  const finishPicker = outcome => {
    if (!onPickerResult) return;
    const reportResult = onPickerResult;
    onPickerResult = null;
    reportResult(outcome);
  };
  const attempt = new AbortController();
  captureLifetime = attempt;
  capturePending = true;
  captureAudio = null;
  status('Choose a window or screen');
  render();
  try {
    const { height, fps } = captureLimits();
    const audioMode = $('sound').value;
    const audioOptions = captureAudioOptions(audioMode);
    // Must run in this click handler: display capture requires transient activation.
    const captured = await navigator.mediaDevices.getDisplayMedia({
      video: { displaySurface: 'window', frameRate: { ideal: fps, max: fps } },
      ...audioOptions,
      selfBrowserSurface: 'exclude', surfaceSwitching: 'exclude'
    });
    if (attempt.signal.aborted) { captured.getTracks().forEach(t => t.stop()); return; }
    captureSource = captured;
    status('Starting screen sharing…');
    render();
    const sourceVideo = captured.getVideoTracks().find(track => track.readyState === 'live');
    if (!sourceVideo) throw new Error('The selected source did not provide live video.');
    const displaySurface = sourceVideo.getSettings().displaySurface ?? 'unknown';
    const { track: audio, returned, published } = selectCaptureAudio(captured.getAudioTracks(), displaySurface, audioMode);
    captureAudio = { requested: audioMode, displaySurface, returned, published };
    displayTrack = sourceVideo;
    sourceVideo.addEventListener('ended', () => {
      if (captureSource === captured) { stopLocal(); status('Screen sharing stopped.'); }
    }, { signal: attempt.signal });
    const onSourceState = state => {
      if (attempt.signal.aborted || shareSourceState === state) return;
      shareSourceState = state;
      if (shareSession && (!context.serverRelay || relayLive)) announceShare();
    };
    if (context.nativePane) {
      const prepared = await prepareVideo(sourceVideo, {
        getWindowGeometry: label => getWindowGeometry(label, attempt.signal), signal: attempt.signal,
        height, fps, onSourceState
      });
      if (attempt.signal.aborted) { prepared.close(); return; }
      preparedVideo = prepared;
    } else {
      configureVideoSource(sourceVideo);
      const captureStateChanged = () => onSourceState(sourceVideo.muted ? 'unavailable' : '');
      sourceVideo.addEventListener('mute', captureStateChanged, { signal: attempt.signal });
      sourceVideo.addEventListener('unmute', captureStateChanged, { signal: attempt.signal });
      captureStateChanged();
    }
    const video = preparedVideo?.track ?? sourceVideo;
    const audioLive = audio?.readyState === 'live';
    if (!audioLive) captureAudio.published = 'none';
    stream = new MediaStream(audioLive ? [video, audio] : [video]);
    let videoOnlyReason;
    if (audioOptions.audio && !audioLive) {
      videoOnlyReason = audioMode === 'application' ? (returned.includes('system')
        ? 'System audio blocked. Video is still sharing.'
        : 'Sharing video only. Select a window and enable application audio.')
        : 'Sharing video only. Select an audio-capable source and enable audio in the capture picker.';
    }
    shareSession = token();
    video.contentHint = displaySurface === 'monitor' ? 'motion' : 'detail';
    if (video !== sourceVideo) video.addEventListener('ended', () => {
      if (captureSource === captured) { stopLocal(true, false); status('The capture stopped producing video.'); }
    }, { signal: attempt.signal });
    for (const track of stream.getAudioTracks()) track.addEventListener('ended', () => {
      if (captureSource === captured) { captureAudioState(); status('Audio capture ended. Video is still sharing.'); }
    });
    $('preview').srcObject = stream;
    presentScreenShare(true);
    finishPicker('shown');
    render();
    if (context.serverRelay) {
      status('Connecting to the server relay…');
      const pc = new RTCPeerConnection({ iceServers: [] });
      relayPublisher = pc;
      const { sender } = relayMedia(pc, video, 'sendonly', 'video', 'video/vp8', [videoEncoding(height, true, fps)]);
      configureVideoSender(sender, true);
      for (const track of stream.getAudioTracks()) relayMedia(pc, track, 'sendonly', 'audio', 'audio/opus');
      monitorRelay(pc, attempt.signal, {
        connected() {
          relayLive = true;
          announceShare();
          status(videoOnlyReason || 'Sharing through the Mumble server.');
          render();
        },
        interrupted() { status('Share interrupted. Reconnecting to the server relay…'); },
        failed() {
          stopLocal(true, false);
          status('The screen share could not reach the server media port.');
        }
      });
      await negotiateRelay(pc, attempt.signal, 'publish');
      configureVideoSender(sender, true);
      return;
    }
    announceShare();
    status(videoOnlyReason || 'Sharing your screen.');
  } catch (e) {
    if (attempt.signal.aborted) return;
    stopLocal(true, false);
    if (e.name === 'NotAllowedError' || e.name === 'AbortError') {
      status('No source was shared.');
      finishPicker('closed');
    } else {
      report(e);
      finishPicker('failed');
    }
  }
  finally {
    finishPicker('closed');
    if (captureLifetime === attempt) { capturePending = false; render(); }
  }
}

function receiveTracks(entry) {
  const { player } = entry;
  const remote = new MediaStream();
  entry.pc.addEventListener('track', ({ track }) => {
    if (watches.get(entry.peer) !== entry) return;
    remote.addTrack(track);
    if (player.video.srcObject !== remote) player.video.srcObject = remote;
    track.addEventListener('ended', () => {
      if (watches.get(entry.peer) !== entry) return;
      if (track.kind === 'video') { unwatch(entry); status('The screen share ended.'); }
      else player.sync();
    }, { signal: entry.lifetime.signal });
    void player.play({ retryAudio: track.kind === 'audio' });
    player.sync();
  }, { signal: entry.lifetime.signal });
}

async function watch(peer, session) {
  if (!context.peers.some(p => p.id === peer) || !isToken(session)) return;
  const existing = watches.get(peer);
  if (existing?.session === session) {
    existing.player.section.scrollIntoView({ block: 'nearest' });
    existing.player.video.focus({ preventScroll: true });
    return;
  }
  if (context.serverRelay && capturePending && !stream) { status('Finish choosing a share source before watching.'); return; }
  if (context.serverRelay && relayMaxStreams === 1 && stream) {
    status('Stop sharing before watching another screen.');
    return;
  }
  if (relayMaxStreams === 1) unwatch(watches.values().next().value, true, false);
  else {
    if (existing) unwatch(existing, true, false);
    if (watches.size >= relayMaxStreams) {
      status('Stop watching one stream before opening another.');
      return;
    }
  }
  const entry = { peer, session, lifetime: new AbortController(), pc: null, timeout: null, audioEnergy: 0, audioDuration: 0,
    requestAcknowledged: false, answerAcknowledged: false, phase: 'Sending screen request…' };
  createWatchPanel(entry);
  watches.set(peer, entry);
  presentScreenShare(true);
  connectionPhase(entry, 'Sending screen request…');
  render();
  if (context.serverRelay) {
    entry.relay = true;
    try {
      const pc = new RTCPeerConnection({ iceServers: [] });
      entry.pc = pc;
      connectionPhase(entry, 'Connecting to the server relay…');
      relayMedia(pc, 'video', 'recvonly', 'video', 'video/vp8');
      relayMedia(pc, 'audio', 'recvonly', 'audio', 'audio/opus');
      receiveTracks(entry);
      monitorRelay(pc, entry.lifetime.signal, {
        connected() {
          entry.phase = 'Connected';
          watchStatus(entry, 'Waiting for video…');
          status('Connected to the server relay.');
          render();
        },
        interrupted() { connectionPhase(entry, 'Reconnecting to the server relay…'); },
        failed() {
          entry.result = 'The server media connection failed. Check that the server media UDP port is reachable.';
          unwatch(entry, true, false);
          status(entry.result);
        }
      });
      await negotiateRelay(pc, entry.lifetime.signal, 'watch', peer);
    }
    catch (error) {
      if (watches.get(entry.peer) === entry) { entry.result = error.message; unwatch(entry, true, false); report(error); }
    }
    return;
  }
  entry.timeout = setTimeout(() => {
    if (watches.get(entry.peer) === entry) { entry.result = setupFailure(entry, context.rtcConfig); unwatch(entry); status(entry.result); }
  }, 90000);
  try {
    await signaler.send(peer, { type: 'request', session });
    if (watches.get(entry.peer) !== entry) return;
    entry.requestAcknowledged = true;
    if (!entry.pc) connectionPhase(entry, 'Request received; waiting for the sharer…');
  } catch (error) {
    if (watches.get(entry.peer) === entry) { entry.result = 'The screen request could not be delivered through Mumble. ' + error.message; unwatch(entry, false); status(entry.result); }
  }
}

async function handleSignal(peer, message) {
  if (!context.connected || !context.peers.some(p => p.id === peer) || !isToken(message.session)) return;
  const session = message.session;
  if (context.serverRelay) return;
  if (message.type === 'request') {
    if (!stream || session !== shareSession) return;
    if (outgoing.has(peer)) return;
    if (outgoing.size >= 4) { void send(peer, { type: 'reject', session, reason: 'Four people are already watching.' }); return; }
    const pc = new RTCPeerConnection(context.rtcConfig);
    const entry = { pc, session, timeout: null, phase: 'Preparing offer' }; outgoing.set(peer, entry);
    status('A viewer requested your screen. Preparing the connection…');
    render();
    entry.timeout = setTimeout(() => closeOutgoing(peer), 90000);
    pc.addEventListener('connectionstatechange', () => {
      if (outgoing.get(peer) !== entry) return;
      if (pc.connectionState === 'connected') { clearTimeout(entry.timeout); status('Sharing your screen.'); }
      entry.phase = pc.connectionState === 'connected' ? 'Live' : pc.connectionState;
      if (['failed', 'closed'].includes(pc.connectionState)) closeOutgoing(peer);
      render();
    });
    try {
      const { height, fps } = captureLimits();
      for (const track of stream.getTracks()) pc.addTransceiver(track, { direction: 'sendonly', streams: [stream],
        sendEncodings: track.kind === 'video' ? [videoEncoding(height, false, fps)] : undefined });
      entry.phase = 'Gathering network addresses';
      const sdp = await createDescription(pc, true, { progress: text => { entry.note = text; } });
      if (outgoing.get(peer) === entry && shareSession === session) {
        entry.phase = 'Sending offer'; status('Sending the connection offer through Mumble…');
        await signaler.send(peer, { type: 'offer', session, description: sdp });
        if (outgoing.get(peer) === entry && pc.connectionState !== 'connected') { entry.phase = 'Waiting for answer'; status('Offer received by viewer. Waiting for the reply…'); }
      }
    } catch (e) {
      if (outgoing.get(peer) === entry) {
        entry.result = e.message;
        void send(peer, { type: 'reject', session, reason: 'The sharer could not prepare the connection. ' + e.message });
        closeOutgoing(peer); report(e);
      }
    }
    render(); return;
  }
  if (message.type === 'answer') {
    const entry = outgoing.get(peer);
    if (entry?.session === session && message.description?.type === 'answer' && typeof message.description.sdp === 'string') {
      await entry.pc.setRemoteDescription(message.description);
      await entry.pc.addIceCandidate(null); // Full description: no more trickle candidates will follow.
    }
    return;
  }
  if (message.type === 'leave') { if (outgoing.get(peer)?.session === session) closeOutgoing(peer); return; }
  const entry = watches.get(peer);
  if (entry?.session !== session) return;
  if (message.type === 'reject') { unwatch(entry, false); status(typeof message.reason === 'string' ? message.reason.slice(0, 200) : 'Share unavailable.'); return; }
  if (message.type === 'bye') { unwatch(entry, false); status('The screen share ended.'); return; }
  if (message.type !== 'offer' || entry.pc || message.description?.type !== 'offer' || typeof message.description.sdp !== 'string') return;
  entry.requestAcknowledged = true;
  connectionPhase(entry, 'Offer received; gathering network addresses…');
  const pc = new RTCPeerConnection(context.rtcConfig); entry.pc = pc;
  receiveTracks(entry);
  pc.addEventListener('connectionstatechange', () => {
    if (watches.get(entry.peer) !== entry) return;
    if (pc.connectionState === 'connected') { clearTimeout(entry.timeout); entry.phase = 'Live'; watchStatus(entry, 'Live'); status('Receiving screen.'); render(); }
    if (pc.connectionState === 'disconnected') { watchStatus(entry, 'Reconnecting…'); status('Screen connection interrupted.'); }
    if (['failed', 'closed'].includes(pc.connectionState)) { entry.result = setupFailure(entry, context.rtcConfig); unwatch(entry, false); status(entry.result); }
  });
  try {
    await pc.setRemoteDescription(message.description);
    await pc.addIceCandidate(null);
    const sdp = await createDescription(pc, false, { progress: text => { entry.note = text; }, signal: entry.lifetime.signal });
    if (watches.get(entry.peer) === entry) {
      connectionPhase(entry, 'Sending connection reply…');
      await signaler.send(peer, { type: 'answer', session, description: sdp });
      if (watches.get(entry.peer) === entry) { entry.answerAcknowledged = true; connectionPhase(entry, 'Messages exchanged; checking the network path…'); }
    }
  } catch (e) { if (watches.get(entry.peer) === entry) { entry.result = e.message; unwatch(entry); report(e); } }
}

function updateContext(next) {
  const changed = next.epoch !== context.epoch;
  const closePreviousPane = changed && (stream || watches.size);
  if (changed) {
    nativePickerHost = null;
    stopAll();
    relayMaxStreams = 1;
    relayCapabilityId = null;
    fullscreenRequestId = null;
  }
  const oldPeers = new Set(context.peers.map(p => p.id));
  context = next;
  if (closePreviousPane) presentScreenShare(false);
  if (changed && context.nativePane) post({ type: 'paneReady', epoch: context.epoch });
  if (changed && context.connected && context.serverRelay) {
    relayCapabilityId = token();
    post({ type: 'relay', epoch: context.epoch, body: { id: relayCapabilityId, mode: 'capabilities' } });
  }
  applyLocale(next.locale);
  applyTheme();
  for (const id of oldPeers) if (!context.peers.some(p => p.id === id)) {
    closeOutgoing(id);
    unwatch(watches.get(id), context.serverRelay);
    signaler.removePeer(id); presence.delete(id);
  }
  if (changed) status(context.connected ? 'Ready.' : 'Join a Mumble channel to share.');
  if (context.connected && (changed || context.peers.some(p => !oldPeers.has(p.id)))) announceShare();
  render();
}

bridge?.addEventListener('message', event => {
  const message = event.data;
  if (!message || typeof message !== 'object') return;
  if (message.type === 'captureGeometry') geometryRequests.get(message.id)?.(message.geometry);
  if (message.type === 'context') updateContext(message);
  if (message.type === 'pickerHost' && message.epoch === context.epoch && context.nativePane) {
    nativePickerHost = message.active === true ? message : null;
    render();
  }
  if (message.type === 'packet' && message.epoch === context.epoch && context.peers.some(p => p.id === message.sender))
    void signaler.receive(message.sender, message.packet).catch(report);
  if (message.type === 'error' && typeof message.message === 'string') status(message.message);
  if (message.type === 'fullscreenResult' && message.epoch === context.epoch && message.id === fullscreenRequestId) {
    fullscreenRequestId = null;
    if (fullscreenWatch) {
      const entry = fullscreenWatch;
      if (message.enabled !== true) fullscreenWatch = null;
      entry.player.setHostFullscreen(message.enabled === true);
      updateVoiceOverlay();
    }
  }
  if (message.type === 'fullscreen' && !fullscreenRequestId && message.enabled === false && fullscreenWatch) {
    const entry = fullscreenWatch;
    fullscreenWatch = null;
    entry.player.setHostFullscreen(false);
    updateVoiceOverlay();
  }
  if (message.type === 'speaker' && message.epoch === context.epoch) {
    context.speakers ??= {};
    if (talkingIcons[message.state]) context.speakers[message.user] = message.state;
    else delete context.speakers[message.user];
    updateVoiceOverlay();
  }
  if (message.type === 'watchPeer' && message.epoch === context.epoch) {
    const session = liveSession(message.user);
    if (session) void watch(message.user, session).catch(report);
  }
  if (message.type === 'relay' && message.epoch === context.epoch) {
    const body = message.body;
    if (relayCapabilityId && body?.id === relayCapabilityId && body.type === 'capabilities') {
      relayCapabilityId = null;
      if (Number.isInteger(body.maxStreams) && body.maxStreams > 1) {
        relayMaxStreams = Math.min(maxWatchStreams, body.maxStreams);
        render();
      }
    }
    const request = relayRequests.get(body?.id);
    if (request && body.type === 'answer' && typeof body.sdp === 'string') request.resolve({ type: 'answer', sdp: body.sdp });
    if (request && body.type === 'error' && typeof body.error === 'string') request.reject(new Error(body.error));
  }
});
$('share').addEventListener('click', () => void startShare());
$('leave-picker').addEventListener('click', () => {
  if (nativePickerHost?.canCancel && !captureSource && !stream && !watches.size) {
    post({ type: 'cancelPicker', epoch: context.epoch });
  }
});
// WebView invokes this fixed entry point for the native toolbar click.
if (bridge) Object.defineProperty(window, 'mumbleRequestScreenShare', { value: () => {
  const epoch = context.epoch;
  const finish = outcome => post({ type: 'pickerResult', epoch, outcome });
  if (stream) {
    presentScreenShare(true);
    finish('shown');
  } else void startShare(finish);
} });
$('stop').addEventListener('click', () => { stopLocal(); status('Screen sharing stopped.'); });
$('sound').addEventListener('change', () => { persistCapturePreferences(); render(); });
$('resolution').addEventListener('change', updateCaptureLimits);
$('framerate').addEventListener('change', updateCaptureLimits);
function renderFill(entry) {
  const fill = entry.player.section.classList.contains('fill-video');
  const button = entry.elements.fill;
  button.setAttribute('aria-pressed', String(fill));
  const label = t(fill ? 'Fit video' : 'Fill video');
  button.querySelector('span').textContent = label;
  button.setAttribute('aria-label', entry.label(label));
  button.title = t(fill ? 'Show the entire source image' : 'Fill the display by cropping the video edges');
}
for (const [id, control, key] of [['voice-mute', 'mute', 'voiceMuted'], ['voice-deafen', 'deafen', 'voiceDeafened']]) {
  $(id).addEventListener('click', () => post({ type: 'voiceControl', epoch: context.epoch, control, enabled: !context[key] }));
}
$('details').addEventListener('click', () => { refreshDetails(); $('connection-dialog').showModal(); });
$('close-details').addEventListener('click', () => $('connection-dialog').close());
$('copy-details').addEventListener('click', () => {
  refreshDetails(); $('connection-report').select();
  void navigator.clipboard.writeText($('connection-report').value).catch(() => { $('connection-advice').textContent = t('Press Ctrl+C to copy the selected report.'); });
});
$('preview').addEventListener('contextmenu', event => event.preventDefault());
let readingStats = false;
async function updateWatchStats(entry) {
  if (!entry.pc) return;
  try {
    const stats = await entry.pc.getStats();
    if (watches.get(entry.peer) !== entry) return;
    let audioLevel = 0;
    for (const item of stats.values()) if (item.type === 'inbound-rtp' && !item.isRemote) {
      if (item.kind === 'audio') {
        const duration = item.totalSamplesDuration - entry.audioDuration;
        const energy = item.totalAudioEnergy - entry.audioEnergy;
        audioLevel = Number.isFinite(item.audioLevel) ? item.audioLevel
          : duration > 0 && energy >= 0 ? Math.sqrt(energy / duration) : 0;
        entry.audioDuration = item.totalSamplesDuration || 0;
        entry.audioEnergy = item.totalAudioEnergy || 0;
      }
      if (item.kind === 'video') {
        entry.media = receivedVideo(item, entry.previousVideo);
        entry.previousVideo = item;
        const sourceState = watchedSourceState(entry);
        if (sourceState && entry.pc.connectionState === 'connected') {
          watchStatus(entry, sourceState === 'minimized' ? 'Window minimized' : 'Video unavailable');
        } else if (entry.media.framesDecoded > 0 && entry.pc.connectionState === 'connected') {
          if (entry.phase !== 'Live') { entry.phase = 'Live'; status('Receiving screen.'); }
          watchStatus(entry, 'Live', entry.media);
        }
      }
    }
    entry.elements['audio-level'].value = Math.max(0, Math.min(1, audioLevel * 4));
  } catch { /* A closed or replaced peer has no stats to display. */ }
}
setInterval(async () => {
  if ($('connection-dialog').open) refreshDetails();
  if (readingStats || !watches.size) return;
  readingStats = true;
  try { await Promise.all([...watches.values()].map(updateWatchStats)); }
  finally { readingStats = false; }
}, 1000);
setInterval(() => signaler.tick(), 100);
setInterval(() => {
  if (context.connected) announceShare();
  render();
}, 20000);
window.addEventListener('beforeunload', stopAll);
post({ type: 'ready' });
if (!bridge) status('Open screen sharing from Mumble.');
render();
