# Модули и их функции

## 1. Модуль common (Конфигурация и аргументы)

- app_context.hpp / app_context.cpp:
  - LoadConfig() — читает настройки (порт, качество, путь по умолчанию) из файла конфигурации.
  - SaveConfig() — сохраняет текущие настройки пользователя на диск.
  - GetConfig() / UpdateConfig() — потокобезопасно возвращает или обновляет глобальную структуру настроек.
  - InitLogger() / Log() — инициализирует систему логирования и записывает события с уровнями важности.
- cli_parser.hpp / cli_parser.cpp:
  - ParseArgs() — разбирает аргументы командной строки (--host, --master, --connect, --port).
  - PrintHelp() — выводит справку по доступным ключам запуска в консоль.
  - ValidateOptions() — проверяет корректность IP-адресов, портов и комбинаций флагов.

## 2. Модуль crypto (Шифрование и аутентификация)

- crypto_session.hpp / crypto_session.cpp:
  - GenerateKeyPair() — создаёт эфемерную пару ключей X25519 для текущей сессии.
  - DeriveSharedSecret() — вычисляет общий секретный ключ по протоколу Диффи-Хеллмана.
  - VerifyPasswordHmac() — проверяет пароль доступа через HMAC-SHA256 без его передачи в открытом виде.
  - EncryptPacket() — шифрует полезную нагрузку с помощью AES-256-GCM или ChaCha20-Poly1305.
  - DecryptPacket() — расшифровывает входящий пакет и проверяет его тег целостности.

## 3. Модуль network (Сеть, обнаружение и мультиплексирование)

- tcp_transport.hpp / tcp_transport.cpp:
  - BindAndListen() — открывает сокет и переводит его в режим ожидания входящих подключений.
  - AcceptClient() — принимает входящее TCP-соединение и настраивает TCP_NODELAY.
  - ConnectToHost() — устанавливает исходящее соединение с удалённым сервером.
  - SendRaw() / ReceiveRaw() — отправляет и читает точное количество байт из сокета.
  - Disconnect() — корректно закрывает сокет и освобождает сетевые ресурсы.
- lan_discovery.hpp / lan_discovery.cpp:
  - StartBroadcaster() — периодически рассылает UDP-маяки с именем хоста и портом в локальной сети.
  - StartListener() — прослушивает широковещательный порт и собирает список доступных серверов.
  - GetDiscoveredHosts() — возвращает актуальный список найденных машин в LAN.
  - Stop() — останавливает фоновые потоки обнаружения.
- heartbeat.hpp / heartbeat.cpp:
  - Start() / Stop() — запускает и останавливает таймер проверки активности соединения.
  - SendPing() — отправляет контрольный пакет с текущей временной меткой.
  - OnPongReceived() — обновляет время последнего отклика и вычисляет задержку (RTT).
  - IsConnectionAlive() — проверяет, не превышен ли таймаут ожидания ответа.
- multiplexer.hpp / multiplexer.cpp:
  - RegisterChannel() — привязывает обработчик к конкретному типу трафика (видео, аудио, ввод, консоль, файлы).
  - SendMessage() — упаковывает данные в фрейм с заголовком канала, шифрует и ставит в очередь отправки.
  - ProcessIncomingLoop() — читает фреймы из сети, расшифровывает и маршрутизирует их в нужный канал.

## 4. Модуль video (Захват, кодирование и рендеринг экрана)

- dxgi_capturer.hpp / dxgi_capturer.cpp:
  - Initialize() — инициализирует D3D11 устройство и интерфейс IDXGIOutputDuplication.
  - CaptureFrame() — получает новый кадр рабочего стола и список изменённых областей (DirtyRects).
  - ReinitializeOnDesktopSwitch() — пересоздаёт дубликатор при смене рабочего стола (экран блокировки, UAC).
  - GetResolution() — возвращает текущую ширину и высоту захватываемого монитора.
- tile_encoder.hpp / tile_encoder.cpp:
  - SplitIntoTiles() — разбивает кадр или изменённые прямоугольники на сетку тайлов.
  - ComputeTileHash() — вычисляет быстрый хэш тайла для отсечения неизменившихся участков.
  - EncodeTile() — сжимает изменённый тайл (например, через Zstd, LZ4 или JPEG/WebP).
  - DecodeTile() — распаковывает входящий тайл в буфер пикселей на стороне клиента.
- gpu_renderer.hpp / gpu_renderer.cpp:
  - InitializeSwapChain() — создаёт D3D11 текстуру экрана и цепочку буферов для окна.
  - UpdateTileRegion() — копирует декодированные пиксели тайла в соответствующую область GPU-текстуры.
  - RenderFrame() — отрисовывает текстуру с учётом масштабирования и пропорций окна.
  - ResizeBuffers() — обновляет размеры буферов при изменении размера окна клиента.
- rate_controller.hpp / rate_controller.cpp:
  - RecordFrameSent() — фиксирует объём отправленных байт и время кодирования кадра.
  - UpdateNetworkMetrics() — принимает данные о текущем пинге и скорости очереди отправки.
  - CalculateTargetFps() — вычисляет оптимальную частоту кадров под текущую пропускную способность.
  - GetCompressionQuality() — регулирует степень сжатия тайлов при падении скорости канала.

## 5. Модуль audio (Передача звука)

- wasapi_capturer.hpp / wasapi_player.cpp:
  - InitializeLoopback() — настраивает WASAPI в режиме петли (Loopback) для захвата системного звука.
  - StartCapture() / StopCapture() — управляет потоком чтения аудиосэмплов.
  - EncodeAudioChunk() — сжимает PCM-данные кодеком Opus перед отправкой по сети.
- wasapi_player.hpp / wasapi_player.cpp:
  - InitializePlayback() — открывает аудиоустройство вывода по умолчанию через WASAPI.
  - PushAudioPacket() — декодирует пакет Opus и помещает сэмплы в кольцевой буфер воспроизведения.
  - SetVolume() / SetMute() — управляет громкостью удалённого звука на клиенте.

## 6. Модуль input (Управление вводом и буфер обмена)

- master_capture.hpp / master_capture.cpp:
  - HandleMouseMove() — преобразует координаты курсора окна в нормализованные координаты (0..65535).
  - HandleMouseButton() / HandleMouseWheel() — фиксирует нажатия кнопок и прокрутку колеса мыши.
  - HandleKeyEvent() — считывает скан-коды клавиш и состояние модификаторов.
- sys_key_hook.hpp / sys_key_hook.cpp:
  - InstallHook() / RemoveHook() — устанавливает и снимает низкоуровневый хук WH_KEYBOARD_LL.
  - LowLevelKeyboardProc() — перехватывает системные комбинации (Alt+Tab, Win, Ctrl+Esc) при активном окне.
  - SetCaptureActive() — включает или отключает перехват при потере фокуса окном.
- host_injector.hpp / host_injector.cpp:
  - InjectMouseMove() — перемещает курсор на хосте через WinAPI SendInput.
  - InjectMouseClick() / InjectMouseWheel() — эмулирует клики и скроллинг.
  - InjectKeyEvent() — эмулирует нажатие и отпускание клавиш по скан-кодам.
  - ReleaseAllKeys() — принудительно отпускает все зажатые клавиши при разрыве связи.
- clipboard_sync.hpp / clipboard_sync.cpp:
  - StartMonitor() / StopMonitor() — подписывается на системные уведомления AddClipboardFormatListener.
  - ReadLocalClipboard() — извлекает текст или список файлов из буфера обмена.
  - WriteRemoteClipboard() — записывает полученные по сети данные в локальный буфер обмена без зацикливания.

## 7. Модуль shell (Удалённый терминал)

- conpty_session.hpp / conpty_session.cpp:
  - CreatePseudoConsole() — создаёт псевдоконсоль Windows (CreatePseudoConsole) и каналы ввода-вывода.
  - SpawnShellProcess() — запускает cmd.exe или powershell.exe, привязанный к ConPTY.
  - WriteInput() — передаёт нажатия клавиш пользователя в стандартный ввод оболочки.
  - ResizeConsole() — изменяет количество строк и столбцов терминала (ResizePseudoConsole).
  - Terminate() — завершает процесс оболочки и закрывает дескрипторы каналов.
- stream_worker.hpp / stream_worker.cpp:
  - StartReading() — запускает фоновый поток чтения вывода из канала ConPTY.
  - StopReading() — безопасно прерывает чтение при закрытии терминала.
  - FlushBuffer() — отправляет накопленный вывод терминала по сетевому каналу.
- ansi_parser.hpp / ansi_parser.cpp:
  - FeedData() — принимает поток байт с управляющими последовательностями VT100/ANSI.
  - ParseEscapeSequence() — разбирает коды цветов, перемещения курсора и очистки экрана.
  - GetScreenBuffer() — возвращает актуальную сетку символов и атрибутов для отрисовки в UI.

## 8. Модуль fs (Файловый менеджер и передача файлов)

- host_fs_provider.hpp / host_fs_provider.cpp:
  - GetLogicalDrives() — возвращает список доступных дисков (C:\, D:\) и их свободное место.
  - ListDirectory() — читает содержимое каталога (имена, размеры, даты изменения, атрибуты).
  - CreateDirectory() / DeletePath() — создаёт папки и удаляет файлы или директории на хосте.
  - GetFileMetadata() — возвращает точный размер и права доступа к конкретному файлу.
- transfer_engine.hpp / transfer_engine.cpp:
  - EnqueueUpload() / EnqueueDownload() — добавляет файл или папку в очередь передачи.
  - ProcessNextChunk() — читает или записывает очередной блок файла (например, по 64 КБ).
  - PauseTransfer() / CancelTransfer() — приостанавливает или отменяет активную загрузку.
  - GetTransferProgress() — возвращает процент выполнения и текущую скорость в байтах/сек.
- integrity_verifier.hpp / integrity_verifier.cpp:
  - ComputeFileSha256() — потоково вычисляет контрольную сумму SHA-256 файла на диске.
  - VerifyChecksum() — сверяет хэш принятого файла с эталонным значением от отправителя.

## 9. Модуль app (Оркестрация и графический интерфейс)

- orchestrator.hpp / orchestrator.cpp:
  - StartHostMode() — запускает серверную часть (захват экрана, звука, инъекцию ввода, ConPTY).
  - StartMasterMode() — запускает клиентскую часть и открывает стартовое меню подключения.
  - ConnectToPeer() — координирует рукопожатие, аутентификацию и запуск всех рабочих потоков.
  - Shutdown() — централизованно останавливает все модули перед выходом из программы.
- startup_menu.hpp / startup_menu.cpp:
  - Render() — отрисовывает окно выбора режима (Хост / Клиент), список найденных машин в LAN и форму входа.
  - OnConnectClicked() — валидирует введённый IP/пароль и передаёт команду оркестратору.
- main_window.hpp / main_window.cpp:
  - CreateAppWindow() — регистрирует класс окна Win32 и создаёт главное окно приложения.
  - WndProc() — обрабатывает системные сообщения Windows (ввод, изменение размера, закрытие).
  - RenderToolbar() — рисует верхнюю панель управления (вызов консоли, файлов, настроек, отключение).
- console_window.hpp / console_window.cpp:
  - RenderTerminal() — отрисовывает сетку символов из ansi_parser и мигающий курсор.
  - HandleTerminalInput() — перехватывает ввод с клавиатуры и вставку текста для отправки в ConPTY.
- file_manager_window.hpp / file_manager_window.cpp:
  - RenderDualPane() — отрисовывает двухпанельный интерфейс (локальная и удалённая файловые системы).
  - HandleDragAndDrop() — запускает передачу файлов при перетаскивании между панелями.
  - RenderProgressBar() — отображает прогресс активных загрузок и очередь задач.
- settings_window.hpp / settings_window.cpp:
  - RenderSettingsModal() — отрисовывает вкладки настроек (Видео, Сеть, Безопасность, Звук).
  - ApplyChanges() — применяет новые параметры на лету и сохраняет их через app_context.
- main.cpp:
  - wWinMain() / main() — точка входа в приложение, инициализация COM, парсинг CLI и запуск главного цикла.
