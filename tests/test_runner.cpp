#include "rmt/common/app_context.hpp"
#include "rmt/common/cli_parser.hpp"
#include "rmt/crypto/crypto_session.hpp"
#include "rmt/fs/host_fs_provider.hpp"
#include "rmt/fs/integrity_verifier.hpp"
#include "rmt/fs/transfer_engine.hpp"
#include "rmt/input/clipboard_sync.hpp"
#include "rmt/input/master_capture.hpp"
#include "rmt/network/multiplexer.hpp"
#include "rmt/network/tcp_transport.hpp"
#include "rmt/shell/ansi_parser.hpp"
#include "rmt/video/tile_encoder.hpp"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <source_location>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace rdp::test {

struct TestCaseResult {
    std::string suite;
    std::string name;
    std::string description;
    bool passed = false;
    double duration_ms = 0.0;
    std::string error_message;
    std::vector<std::string> steps_log;
};

class TestReporter {
public:
    static TestReporter& Instance() {
        static TestReporter instance;
        return instance;
    }

    void RegisterTest(
        std::string suite,
        std::string name,
        std::string description,
        std::function<void()> fn
    ) {
        tests_.push_back(RegisteredTest{
            std::move(suite),
            std::move(name),
            std::move(description),
            std::move(fn)
        });
    }

    void LogStep(std::string step) {
        if (current_steps_ != nullptr) {
            current_steps_->push_back(std::move(step));
        }
    }

    int RunAll(const std::filesystem::path& report_dir = "test_reports") {
        std::cout << "====================================================================\n";
        std::cout << "  RemoteDesktopApp — Автоматическое тестирование модулей (C++23)\n";
        std::cout << "====================================================================\n\n";

        results_.clear();
        int passed_count = 0;
        const auto total_start = std::chrono::steady_clock::now();

        for (const auto& t : tests_) {
            TestCaseResult res;
            res.suite = t.suite;
            res.name = t.name;
            res.description = t.description;
            current_steps_ = &res.steps_log;

            const auto start = std::chrono::steady_clock::now();
            try {
                t.fn();
                res.passed = true;
                ++passed_count;
            } catch (const std::exception& ex) {
                res.passed = false;
                res.error_message = ex.what();
            } catch (...) {
                res.passed = false;
                res.error_message = "Неизвестное исключение C++";
            }
            const auto end = std::chrono::steady_clock::now();
            res.duration_ms = std::chrono::duration<double, std::milli>(end - start).count();
            current_steps_ = nullptr;

            std::cout << std::format(
                "[{}] [{}/{}] ({:.2f} мс)\n",
                res.passed ? " PASS " : " FAIL ",
                res.suite,
                res.name,
                res.duration_ms
            );
            if (!res.passed) {
                std::cout << "       Причина: " << res.error_message << "\n";
            }

            results_.push_back(std::move(res));
        }

        const auto total_end = std::chrono::steady_clock::now();
        const double total_ms = std::chrono::duration<double, std::milli>(total_end - total_start).count();
        const int failed_count = static_cast<int>(results_.size()) - passed_count;

        std::cout << "\n--------------------------------------------------------------------\n";
        std::cout << std::format(
            "Итого: {} тестов | Успешно: {} | Провалено: {} | Время: {:.2f} мс\n",
            results_.size(), passed_count, failed_count, total_ms
        );
        std::cout << "--------------------------------------------------------------------\n";

        std::error_code ec;
        std::filesystem::create_directories(report_dir, ec);
        const auto md_path = report_dir / "TEST_REPORT.md";
        const auto xml_path = report_dir / "TEST_REPORT.xml";

        WriteMarkdownReport(md_path, passed_count, failed_count, total_ms);
        WriteJUnitXmlReport(xml_path, failed_count, total_ms);

        std::cout << "Отчёты сохранены:\n";
        std::cout << "  - Markdown: " << std::filesystem::absolute(md_path).string() << "\n";
        std::cout << "  - JUnit XML: " << std::filesystem::absolute(xml_path).string() << "\n";

        return failed_count == 0 ? 0 : 1;
    }

private:
    struct RegisteredTest {
        std::string suite;
        std::string name;
        std::string description;
        std::function<void()> fn;
    };

    static std::string EscapeXml(std::string_view s) {
        std::string out;
        out.reserve(s.size());
        for (char c : s) {
            switch (c) {
                case '&': out += "&amp;"; break;
                case '<': out += "&lt;"; break;
                case '>': out += "&gt;"; break;
                case '"': out += "&quot;"; break;
                case '\'': out += "&apos;"; break;
                default: out.push_back(c); break;
            }
        }
        return out;
    }

    void WriteMarkdownReport(
        const std::filesystem::path& path,
        int passed,
        int failed,
        double total_ms
    ) const {
        std::ofstream out(path, std::ios::binary);
        if (!out.is_open()) return;

        const auto now = std::chrono::system_clock::now();
        const auto time_str = std::format("{:%Y-%m-%d %H:%M:%S}", std::chrono::floor<std::chrono::seconds>(now));
        const double pass_rate = results_.empty() ? 0.0 : (100.0 * passed / static_cast<double>(results_.size()));

        out << "# Протокол автоматического тестирования RemoteDesktopApp\n\n";
        out << "**Дата и время запуска:** " << time_str << "  \n";
        out << "**Общий статус:** " << (failed == 0 ? "УСПЕШНО (PASSED)" : "ЕСТЬ ОШИБКИ (FAILED)") << "  \n";
        out << std::format("**Покрытие и статистика:** всего тестов — **{}**, пройдено — **{}**, провалено — **{}** ({:.1f}%)  \n",
            results_.size(), passed, failed, pass_rate);
        out << std::format("**Общее время выполнения:** {:.2f} мс\n\n", total_ms);

        out << "## 1. Сводная таблица результатов\n\n";
        out << "| № | Модуль | Тест-кейс | Статус | Время (мс) | Описание проверки |\n";
        out << "| :--- | :--- | :--- | :--- | :--- | :--- |\n";

        for (std::size_t i = 0; i < results_.size(); ++i) {
            const auto& r = results_[i];
            out << std::format(
                "| {} | `{}` | {} | {} | {:.2f} | {} |\n",
                i + 1,
                r.suite,
                r.name,
                r.passed ? "PASS" : "**FAIL**",
                r.duration_ms,
                r.description
            );
        }

        out << "\n## 2. Детальный журнал выполнения сценариев\n\n";
        for (std::size_t i = 0; i < results_.size(); ++i) {
            const auto& r = results_[i];
            out << std::format("### {}. [{}] {} — {}\n\n", i + 1, r.suite, r.name, r.passed ? "PASS" : "FAIL");
            out << "- **Цель теста:** " << r.description << "\n";
            out << std::format("- **Длительность:** {:.3f} мс\n", r.duration_ms);
            if (!r.steps_log.empty()) {
                out << "- **Выполненные шаги и проверки:**\n";
                for (const auto& step : r.steps_log) {
                    out << "  - " << step << "\n";
                }
            }
            if (!r.passed) {
                out << "- **Диагностика ошибки:** `" << r.error_message << "`\n";
            }
            out << "\n";
        }
    }

    void WriteJUnitXmlReport(const std::filesystem::path& path, int failed, double total_ms) const {
        std::ofstream out(path, std::ios::binary);
        if (!out.is_open()) return;

        out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
        out << std::format(
            "<testsuite name=\"RemoteDesktopAppTests\" tests=\"{}\" failures=\"{}\" time=\"{:.4f}\">\n",
            results_.size(), failed, total_ms / 1000.0
        );
        for (const auto& r : results_) {
            out << std::format(
                "  <testcase classname=\"{}\" name=\"{}\" time=\"{:.4f}\"",
                EscapeXml(r.suite), EscapeXml(r.name), r.duration_ms / 1000.0
            );
            if (r.passed) {
                out << "/>\n";
            } else {
                out << ">\n";
                out << std::format("    <failure message=\"{}\"/>\n", EscapeXml(r.error_message));
                out << "  </testcase>\n";
            }
        }
        out << "</testsuite>\n";
    }

    std::vector<RegisteredTest> tests_;
    std::vector<TestCaseResult> results_;
    std::vector<std::string>* current_steps_ = nullptr;
};

#define TEST_CASE(suite_name, test_name, desc_text) \
    static void TestFn_##suite_name##_##test_name(); \
    namespace { \
    struct Registrar_##suite_name##_##test_name { \
        Registrar_##suite_name##_##test_name() { \
            ::rdp::test::TestReporter::Instance().RegisterTest( \
                #suite_name, #test_name, desc_text, &TestFn_##suite_name##_##test_name \
            ); \
        } \
    } g_reg_##suite_name##_##test_name; \
    } \
    static void TestFn_##suite_name##_##test_name()

#define STEP(msg) ::rdp::test::TestReporter::Instance().LogStep(msg)

#define EXPECT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            const auto loc = std::source_location::current(); \
            throw std::runtime_error(std::format( \
                "EXPECT_TRUE({}) failed at {}:{}", #cond, \
                std::filesystem::path(loc.file_name()).filename().string(), loc.line() \
            )); \
        } \
    } while (false)

#define EXPECT_EQ(a, b) \
    do { \
        const auto& val_a = (a); \
        const auto& val_b = (b); \
        if (!(val_a == val_b)) { \
            const auto loc = std::source_location::current(); \
            throw std::runtime_error(std::format( \
                "EXPECT_EQ({}, {}) failed at {}:{}", #a, #b, \
                std::filesystem::path(loc.file_name()).filename().string(), loc.line() \
            )); \
        } \
    } while (false)

// ============================================================================
// 1. МОДУЛЬ COMMON (CLI и конфигурация)
// ============================================================================

TEST_CASE(rdp_common, CliParserValidation, "Проверка разбора корректных и ошибочных флагов командной строки") {
    STEP("Разбор валидных аргументов клиента (--master -c 192.168.1.10 -p 4500 --password secret)");
    const std::vector<std::string_view> valid_args = {
        "RemoteDesktopApp.exe", "--master", "-c", "192.168.1.10", "-p", "4500", "--password", "secret"
    };
    auto ok_res = rdp::common::CliParser::ParseArgs(valid_args);
    EXPECT_TRUE(ok_res.has_value());
    EXPECT_EQ(ok_res->mode, rdp::common::RunMode::Master);
    EXPECT_EQ(*ok_res->connect_ip, "192.168.1.10");
    EXPECT_EQ(*ok_res->port, static_cast<std::uint16_t>(4500));

    STEP("Проверка отклонения некорректного IPv4-адреса (999.10.0.1)");
    const std::vector<std::string_view> bad_ip = { "app.exe", "-c", "999.10.0.1" };
    EXPECT_TRUE(!rdp::common::CliParser::ParseArgs(bad_ip).has_value());

    STEP("Проверка отклонения несовместимых флагов (--host и --master одновременно)");
    const std::vector<std::string_view> conflict = { "app.exe", "--host", "--master" };
    EXPECT_TRUE(!rdp::common::CliParser::ParseArgs(conflict).has_value());

    STEP("Проверка отклонения --headless без режима --host");
    const std::vector<std::string_view> bad_headless = { "app.exe", "--master", "--headless" };
    EXPECT_TRUE(!rdp::common::CliParser::ParseArgs(bad_headless).has_value());
}

TEST_CASE(rdp_common, ConfigSaveAndLoad, "Сохранение и загрузка параметров config.json через AppContext") {
    const auto temp_cfg = std::filesystem::temp_directory_path() / "rmt_test_config.json";
    std::filesystem::remove(temp_cfg);

    STEP("Запись тестовой конфигурации на диск");
    auto& ctx = rdp::common::AppContext::Instance();
    rdp::common::AppConfig cfg;
    cfg.port = 4455;
    cfg.target_fps = 90;
    cfg.compression_quality = 75;
    cfg.enable_audio = false;
    ctx.UpdateConfig(cfg);
    EXPECT_TRUE(ctx.SaveConfig(temp_cfg).has_value());

    STEP("Сброс конфигурации в памяти и обратное чтение с диска");
    rdp::common::AppConfig reset_cfg;
    reset_cfg.port = 3390;
    ctx.UpdateConfig(reset_cfg);
    EXPECT_TRUE(ctx.LoadConfig(temp_cfg).has_value());

    const auto loaded = ctx.GetConfig();
    EXPECT_EQ(loaded.port, static_cast<std::uint16_t>(4455));
    EXPECT_EQ(loaded.target_fps, 90u);
    EXPECT_EQ(loaded.enable_audio, false);

    std::filesystem::remove(temp_cfg);
}

// ============================================================================
// 2. МОДУЛЬ CRYPTO (X25519, HMAC-SHA256, AES-256-GCM)
// ============================================================================

TEST_CASE(rdp_crypto, HandshakeAndAesGcmRoundtrip, "Обмен ключами X25519, проверка пароля HMAC и шифрование AES-256-GCM") {
    STEP("Генерация эфемерных ключей X25519 для Клиента и Хоста");
    rdp::crypto::CryptoSession client_crypto;
    rdp::crypto::CryptoSession host_crypto;
    auto client_pub = client_crypto.GenerateKeyPair();
    auto host_pub = host_crypto.GenerateKeyPair();
    EXPECT_TRUE(client_pub.has_value() && host_pub.has_value());

    STEP("Выработка общего сессионного ключа через ECDH + HKDF-SHA256");
    EXPECT_TRUE(client_crypto.DeriveSharedSecret(*host_pub).has_value());
    EXPECT_TRUE(host_crypto.DeriveSharedSecret(*client_pub).has_value());

    STEP("Проверка аутентификации по паролю через Challenge + HMAC-SHA256");
    auto challenge = rdp::crypto::CryptoSession::GenerateChallenge();
    EXPECT_TRUE(challenge.has_value());
    auto valid_hmac = rdp::crypto::CryptoSession::ComputePasswordHmac("SuperSecret2026", *challenge);
    EXPECT_TRUE(valid_hmac.has_value());
    EXPECT_TRUE(rdp::crypto::CryptoSession::VerifyPasswordHmac("SuperSecret2026", *challenge, *valid_hmac));
    EXPECT_TRUE(!rdp::crypto::CryptoSession::VerifyPasswordHmac("WrongPassword", *challenge, *valid_hmac));

    STEP("Шифрование сообщения клиентом и расшифрование на стороне хоста (AES-256-GCM)");
    const std::string secret_msg = "Control command: MouseMove(1024, 768) + Кириллица";
    std::span<const std::uint8_t> plain_span(
        reinterpret_cast<const std::uint8_t*>(secret_msg.data()), secret_msg.size()
    );
    auto encrypted = client_crypto.EncryptPacket(plain_span);
    EXPECT_TRUE(encrypted.has_value());

    auto decrypted = host_crypto.DecryptPacket(*encrypted);
    EXPECT_TRUE(decrypted.has_value());
    std::string restored(reinterpret_cast<const char*>(decrypted->data()), decrypted->size());
    EXPECT_EQ(restored, secret_msg);

    STEP("Проверка защиты от модификации трафика (GCM Tag mismatch при искажении 1 байта)");
    (*encrypted)[encrypted->size() - 5] ^= 0xFF;
    EXPECT_TRUE(!host_crypto.DecryptPacket(*encrypted).has_value());
}

// ============================================================================
// 3. МОДУЛЬ VIDEO (Тайловое кодирование и сжатие Zstd)
// ============================================================================

TEST_CASE(rdp_video, TileEncodingAndDeduplication, "Разбиение кадра на тайлы 64x64, сжатие Zstd и кэш хэшей FNV-1a") {
    rdp::video::TileEncoder encoder(64);
    rdp::video::CapturedFrame frame;
    frame.width = 128;
    frame.height = 128;
    frame.stride = 128 * 4;
    frame.is_full_frame = true;
    frame.bgra_pixels.resize(static_cast<std::size_t>(frame.stride) * frame.height, 0x42);

    STEP("Кодирование первичного кадра 128x128 (ожидается ровно 4 тайла 64x64)");
    auto tiles1 = encoder.EncodeFrameTiles(frame, 3);
    EXPECT_TRUE(tiles1.has_value());
    EXPECT_EQ(tiles1->size(), static_cast<std::size_t>(4));

    STEP("Повторное кодирование идентичного кадра (ожидается 0 тайлов за счёт дедупликации)");
    frame.is_full_frame = false;
    frame.dirty_rects = { rdp::video::Rect{0, 0, 128, 128} };
    auto tiles2 = encoder.EncodeFrameTiles(frame, 3);
    EXPECT_TRUE(tiles2.has_value());
    EXPECT_EQ(tiles2->size(), static_cast<std::size_t>(0));

    STEP("Изменение одного пикселя в правом нижнем квадранте и проверка выборочного обновления");
    frame.bgra_pixels[(100 * frame.stride) + (100 * 4)] = 0xAA;
    auto tiles3 = encoder.EncodeFrameTiles(frame, 3);
    EXPECT_TRUE(tiles3.has_value());
    EXPECT_EQ(tiles3->size(), static_cast<std::size_t>(1));
    EXPECT_EQ((*tiles3)[0].x, static_cast<std::uint16_t>(64));
    EXPECT_EQ((*tiles3)[0].y, static_cast<std::uint16_t>(64));

    STEP("Сериализация и декодирование пакета тайлов на стороне клиента");
    auto wire = rdp::video::TileEncoder::SerializeBatch(128, 128, *tiles3);
    std::uint32_t out_w = 0, out_h = 0;
    auto decoded = rdp::video::TileEncoder::DeserializeAndDecodeBatch(wire, out_w, out_h);
    EXPECT_TRUE(decoded.has_value());
    EXPECT_EQ(out_w, 128u);
    EXPECT_EQ(decoded->size(), static_cast<std::size_t>(1));
    EXPECT_EQ((*decoded)[0].bgra_pixels.size(), static_cast<std::size_t>(64 * 64 * 4));
}

// ============================================================================
// 4. МОДУЛЬ INPUT (Захват координат и буфер обмена)
// ============================================================================

TEST_CASE(rdp_input, MouseNormalizationAndClipboardSerialization, "Нормализация координат мыши и сериализация буфера обмена") {
    STEP("Проверка масштабирования координат окна (1920x1080) в диапазон 0..65535");
    rdp::input::MasterCapture capture;
    const auto center_pkt = capture.HandleMouseMove(960, 540, 0, 0, 1920, 1080);
    EXPECT_EQ(center_pkt.type, rdp::input::InputEventType::MouseMove);
    EXPECT_EQ(center_pkt.norm_x, static_cast<std::uint16_t>(32767));
    EXPECT_EQ(center_pkt.norm_y, static_cast<std::uint16_t>(32767));

    STEP("Проверка бинарной сериализации/десериализации InputPacket (размер ровно 10 байт)");
    auto raw_pkt = rdp::input::MasterCapture::Serialize(center_pkt);
    EXPECT_EQ(raw_pkt.size(), static_cast<std::size_t>(10));
    auto parsed_pkt = rdp::input::MasterCapture::Deserialize(raw_pkt);
    EXPECT_TRUE(parsed_pkt.has_value());
    EXPECT_EQ(parsed_pkt->norm_x, center_pkt.norm_x);

    STEP("Проверка сериализации UTF-8 текста буфера обмена");
    rdp::input::ClipboardPayload clip{ rdp::input::ClipboardDataType::Utf8Text, "Тестовая строка буфера обмена 123" };
    auto clip_bytes = rdp::input::ClipboardSync::Serialize(clip);
    auto clip_restored = rdp::input::ClipboardSync::Deserialize(clip_bytes);
    EXPECT_TRUE(clip_restored.has_value());
    EXPECT_EQ(clip_restored->utf8_text, clip.utf8_text);
}

// ============================================================================
// 5. МОДУЛЬ SHELL (Парсер ANSI / VT100)
// ============================================================================

TEST_CASE(rdp_shell, AnsiVt100SequenceParsing, "Парсинг управляющих последовательностей VT100, цветов SGR и UTF-8") {
    rdp::shell::AnsiParser parser(80, 25);

    STEP("Подача строки с ANSI-цветом (красный текст) и кириллицей");
    parser.FeedData("\x1b[31mОшибка:\x1b[0m ОК");
    const auto snap = parser.GetScreenBuffer();

    EXPECT_EQ(snap.cells[0].codepoint, U'О');
    EXPECT_EQ(snap.cells[0].fg.r, static_cast<std::uint8_t>(197)); // Standard Red
    EXPECT_EQ(snap.cells[8].codepoint, U'О');
    EXPECT_EQ(snap.cells[8].fg.r, static_cast<std::uint8_t>(204)); // Default White

    STEP("Проверка позиционирования курсора ESC[3;5H и очистки экрана ESC[2J");
    parser.FeedData("\x1b[3;5HX");
    const auto snap2 = parser.GetScreenBuffer();
    EXPECT_EQ(snap2.cells[2 * 80 + 4].codepoint, U'X');

    parser.FeedData("\x1b[2J");
    const auto snap3 = parser.GetScreenBuffer();
    EXPECT_EQ(snap3.cells[2 * 80 + 4].codepoint, U' ');
}

// ============================================================================
// 6. МОДУЛЬ FS (SHA-256 и конвейер передачи файлов)
// ============================================================================

TEST_CASE(rdp_fs, FileTransferAndSha256Verification, "Потоковая передача файла между двумя TransferEngine со сверкой SHA-256") {
    const auto temp_dir = std::filesystem::temp_directory_path() / "rmt_fs_test";
    std::filesystem::remove_all(temp_dir);
    std::filesystem::create_directories(temp_dir);

    const auto src_file = temp_dir / "source_payload.bin";
    const auto dst_file = temp_dir / "received_payload.bin";

    STEP("Создание тестового файла размером 150 КБ (3 чанка по 64 КБ)");
    {
        std::ofstream f(src_file, std::ios::binary);
        for (std::size_t i = 0; i < 150 * 1024; ++i) {
            const char byte = static_cast<char>((i * 31 + 7) & 0xFF);
            f.write(&byte, 1);
        }
    }

    STEP("Связывание отправителя (Sender) и получателя (Receiver) через очереди пакетов");
    std::vector<std::vector<std::uint8_t>> to_receiver;
    std::vector<std::vector<std::uint8_t>> to_sender;

    rdp::fs::TransferEngine sender([&](std::vector<std::uint8_t>&& pkt) {
        to_receiver.push_back(std::move(pkt));
    });
    rdp::fs::TransferEngine receiver([&](std::vector<std::uint8_t>&& pkt) {
        to_sender.push_back(std::move(pkt));
    });

    auto task_id = sender.EnqueueUpload(src_file, dst_file.string());
    EXPECT_TRUE(task_id.has_value());

    STEP("Прокачка всех пакетов (TransferInit -> TransferChunk x3 -> TransferComplete -> TransferAck)");
    while (sender.ProcessNextChunk()) {
        for (const auto& pkt : to_receiver) {
            EXPECT_TRUE(receiver.HandleIncomingPacket(pkt).has_value());
        }
        to_receiver.clear();
    }
    for (const auto& ack : to_sender) {
        EXPECT_TRUE(sender.HandleIncomingPacket(ack).has_value());
    }

    STEP("Проверка статуса задач и совпадения контрольных сумм SHA-256");
    const auto sender_tasks = sender.GetAllTasks();
    EXPECT_EQ(sender_tasks.size(), static_cast<std::size_t>(1));
    EXPECT_EQ(sender_tasks[0].state, rdp::fs::TransferState::Completed);

    auto src_hash = rdp::fs::IntegrityVerifier::ComputeFileSha256(src_file);
    auto dst_hash = rdp::fs::IntegrityVerifier::ComputeFileSha256(dst_file);
    EXPECT_TRUE(src_hash.has_value() && dst_hash.has_value());
    EXPECT_EQ(*src_hash, *dst_hash);

    std::filesystem::remove_all(temp_dir);
}

// ============================================================================
// 7. МОДУЛЬ NETWORK (Loopback TCP + Шифрованный Multiplexer)
// ============================================================================

TEST_CASE(rdp_network, LoopbackTcpMultiplexerExchange, "Передача зашифрованных кадров по локальному TCP-соединению (127.0.0.1)") {
    EXPECT_TRUE(rdp::network::EnsureWinsockInitialized().has_value());

    STEP("Запуск TCP-сервера на локальном порту 127.0.0.1:45891");
    constexpr std::uint16_t kTestPort = 45891;
    rdp::network::TcpTransport server_listener;
    EXPECT_TRUE(server_listener.BindAndListen("127.0.0.1", kTestPort).has_value());

    rdp::network::TcpTransport client_sock;
    EXPECT_TRUE(client_sock.ConnectToHost("127.0.0.1", kTestPort, 2000).has_value());

    auto accepted_res = server_listener.AcceptClient();
    EXPECT_TRUE(accepted_res.has_value());
    rdp::network::TcpTransport server_client_sock = std::move(*accepted_res);

    STEP("Установка криптографической сессии и запуск Multiplexer на обеих сторонах");
    rdp::crypto::CryptoSession c_crypto, s_crypto;
    auto c_pub = c_crypto.GenerateKeyPair();
    auto s_pub = s_crypto.GenerateKeyPair();
    EXPECT_TRUE(c_crypto.DeriveSharedSecret(*s_pub).has_value());
    EXPECT_TRUE(s_crypto.DeriveSharedSecret(*c_pub).has_value());

    rdp::network::Multiplexer client_mux(client_sock, c_crypto);
    rdp::network::Multiplexer server_mux(server_client_sock, s_crypto);

    std::string received_payload;
    server_mux.RegisterChannel(rdp::network::ChannelId::Control, [&](std::span<const std::uint8_t> data) {
        received_payload.assign(reinterpret_cast<const char*>(data.data()), data.size());
    });
    server_mux.StartReceiveLoop();

    STEP("Отправка зашифрованного сообщения по каналу Control");
    const std::string ping_msg = "HELLO_SECURE_MULTIPLEXER";
    EXPECT_TRUE(client_mux.SendMessage(
        rdp::network::ChannelId::Control,
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(ping_msg.data()), ping_msg.size())
    ).has_value());

    for (int i = 0; i < 50 && received_payload.empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    server_mux.StopReceiveLoop();
    client_sock.Disconnect();
    server_listener.Disconnect();

    EXPECT_EQ(received_payload, ping_msg);
}

} // namespace rdp::test

int main(int argc, char* argv[]) {
    std::filesystem::path report_dir = "test_reports";
    if (argc > 1) {
        report_dir = argv[1];
    }
    return rdp::test::TestReporter::Instance().RunAll(report_dir);
}
