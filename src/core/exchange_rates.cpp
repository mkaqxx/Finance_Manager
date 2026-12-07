#include "exchange_rates.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif

namespace {

const std::unordered_set<std::string>& target_currencies() {
    static const std::unordered_set<std::string> kTargets = {"USD", "EUR", "RUB"};
    return kTargets;
}

int currency_sort_order(const std::string& code) {
    if (code == "USD") return 0;
    if (code == "EUR") return 1;
    if (code == "RUB") return 2;
    return 3;
}

std::string current_ymd_string() {
    auto now = std::chrono::system_clock::now();
    std::chrono::year_month_day ymd{std::chrono::floor<std::chrono::days>(now)};
    std::ostringstream ss;
    ss << std::setw(4) << std::setfill('0') << static_cast<int>(ymd.year()) << '-'
       << std::setw(2) << std::setfill('0') << static_cast<unsigned>(ymd.month()) << '-'
       << std::setw(2) << std::setfill('0') << static_cast<unsigned>(ymd.day());
    return ss.str();
}

#ifdef _WIN32
std::expected<std::string, AppError> http_get_nbrb() {
    HINTERNET hSession = WinHttpOpen(
        L"FinanceManager/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSession) {
        return std::unexpected(AppError{ErrorCode::IoError, "Не удалось инициализировать WinHTTP"});
    }

    // Ограничиваем таймауты (3 сек на соединение и чтение), чтобы UI не зависал без сети
    WinHttpSetTimeouts(hSession, 3000, 3000, 3000, 4000);

    HINTERNET hConnect = WinHttpConnect(hSession, L"api.nbrb.by", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return std::unexpected(AppError{ErrorCode::IoError, "Не удалось подключиться к api.nbrb.by"});
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect,
        L"GET",
        L"/exrates/rates?periodicity=0",
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return std::unexpected(AppError{ErrorCode::IoError, "Не удалось создать HTTP-запрос к НБРБ"});
    }

    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, nullptr)) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return std::unexpected(AppError{ErrorCode::IoError, "Нет ответа от сервера НБРБ"});
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(
        hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &statusCode,
        &statusSize,
        WINHTTP_NO_HEADER_INDEX);

    if (statusCode < 200 || statusCode >= 300) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return std::unexpected(AppError{
            ErrorCode::IoError,
            "Сервер НБРБ вернул код ошибки: " + std::to_string(statusCode)
        });
    }

    std::string response;
    DWORD bytesAvailable = 0;
    while (WinHttpQueryDataAvailable(hRequest, &bytesAvailable) && bytesAvailable > 0) {
        std::string chunk(bytesAvailable, '\0');
        DWORD bytesRead = 0;
        if (!WinHttpReadData(hRequest, chunk.data(), bytesAvailable, &bytesRead)) {
            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            return std::unexpected(AppError{ErrorCode::IoError, "Ошибка чтения ответа от НБРБ"});
        }
        chunk.resize(bytesRead);
        response += chunk;
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return response;
}
#endif

} // namespace

std::expected<std::vector<ExchangeRate>, AppError> NbrbRateProvider::parse_nbrb_json(const std::string& raw_json) {
    json parsed;
    try {
        parsed = json::parse(raw_json);
    } catch (const std::exception& e) {
        return std::unexpected(AppError{
            ErrorCode::ParseError,
            "Ошибка парсинга ответа НБРБ: " + std::string(e.what())
        });
    }

    if (!parsed.is_array()) {
        return std::unexpected(AppError{
            ErrorCode::ParseError,
            "Неожиданный формат ответа API НБРБ (ожидался JSON-массив)"
        });
    }

    std::vector<ExchangeRate> result;
    const auto& targets = target_currencies();

    for (const auto& item : parsed) {
        if (!item.is_object()) continue;
        std::string abbr = item.value("Cur_Abbreviation", "");
        if (!targets.contains(abbr)) continue;

        int scale = item.value("Cur_Scale", 1);
        double rate = item.value("Cur_OfficialRate", 0.0);
        std::string raw_date = item.value("Date", "");
        std::string short_date = raw_date.size() >= 10 ? raw_date.substr(0, 10) : raw_date;

        if (rate <= 0.0 || scale <= 0) continue;

        result.push_back(ExchangeRate{abbr, scale, rate, short_date});
    }

    if (result.empty()) {
        return std::unexpected(AppError{
            ErrorCode::NotFound,
            "В ответе НБРБ не найдены целевые валюты (USD, EUR, RUB)"
        });
    }

    std::sort(result.begin(), result.end(), [](const ExchangeRate& a, const ExchangeRate& b) {
        return currency_sort_order(a.code) < currency_sort_order(b.code);
    });

    return result;
}

std::expected<std::vector<ExchangeRate>, AppError> NbrbRateProvider::fetch_rates() const {
#ifdef _WIN32
    auto body = http_get_nbrb();
    if (!body) {
        return std::unexpected(body.error());
    }
    return parse_nbrb_json(*body);
#else
    return std::unexpected(AppError{
        ErrorCode::IoError,
        "Загрузка курсов по сети поддерживается только в Windows-сборке"
    });
#endif
}

CurrencyRatesService::CurrencyRatesService(
    std::unique_ptr<IRateProvider> provider,
    std::filesystem::path cache_path)
    : provider(std::move(provider)), cache_path(std::move(cache_path)) {}

void CurrencyRatesService::load_cache_from_disk() {
    if (has_loaded_cache) return;
    has_loaded_cache = true;

    std::error_code ec;
    if (cache_path.empty() || !std::filesystem::exists(cache_path, ec)) return;

    std::ifstream ifs(cache_path);
    if (!ifs.is_open()) return;

    try {
        json j = json::parse(ifs);
        cached_date = j.value("updated_at", "");
        if (j.contains("rates") && j["rates"].is_array()) {
            for (const auto& r : j["rates"]) {
                ExchangeRate rate;
                rate.code = r.value("code", "");
                rate.scale = r.value("scale", 1);
                rate.rate = r.value("rate", 0.0);
                rate.date = r.value("date", cached_date);
                if (!rate.code.empty() && rate.rate > 0.0 && rate.scale > 0) {
                    cached_rates.push_back(std::move(rate));
                }
            }
        }
    } catch (...) {
        cached_rates.clear();
        cached_date.clear();
    }
}

void CurrencyRatesService::save_cache_to_disk() const {
    if (cache_path.empty() || cached_rates.empty()) return;

    json j;
    j["updated_at"] = cached_date;
    j["rates"] = json::array();
    for (const auto& r : cached_rates) {
        j["rates"].push_back({
            {"code", r.code},
            {"scale", r.scale},
            {"rate", r.rate},
            {"date", r.date}
        });
    }

    std::ofstream ofs(cache_path);
    if (ofs.is_open()) {
        ofs << j.dump(4);
    }
}

std::expected<ExchangeRatesResult, AppError> CurrencyRatesService::get_rates(bool force_refresh) {
    load_cache_from_disk();

    const std::string today = current_ymd_string();
    if (!force_refresh && !cached_rates.empty() && cached_date == today) {
        return ExchangeRatesResult{cached_rates, cached_date, false, ""};
    }

    if (!provider) {
        if (!cached_rates.empty()) {
            return ExchangeRatesResult{
                cached_rates,
                cached_date,
                true,
                "Провайдер курсов не настроен, показаны сохраненные данные"
            };
        }
        return std::unexpected(AppError{ErrorCode::Unknown, "Провайдер курсов не настроен"});
    }

    auto fresh = provider->fetch_rates();
    if (fresh) {
        cached_rates = std::move(*fresh);
        cached_date = cached_rates.front().date;
        save_cache_to_disk();
        return ExchangeRatesResult{cached_rates, cached_date, false, ""};
    }

    // Если сеть недоступна, но есть кэш — возвращаем кэшированные курсы с предупреждением
    if (!cached_rates.empty()) {
        return ExchangeRatesResult{
            cached_rates,
            cached_date,
            true,
            fresh.error().message
        };
    }

    return std::unexpected(fresh.error());
}

json CurrencyRatesService::to_json(const ExchangeRatesResult& result) {
    json out;
    out["updated_at"] = result.updated_at;
    out["from_cache"] = result.from_cache;
    out["warning"] = result.warning;
    out["rates"] = json::array();

    for (const auto& r : result.rates) {
        out["rates"].push_back({
            {"code", r.code},
            {"scale", r.scale},
            {"rate", r.rate},
            {"unit_rate", r.unit_rate()},
            {"date", r.date}
        });
    }
    return out;
}
