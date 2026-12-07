#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "../json.hpp"
#include "../utils/error.h"

using json = nlohmann::json;

// Модель курса одной валюты по отношению к BYN
struct ExchangeRate {
    std::string code;       // Буквенный код валюты (USD, EUR, RUB)
    int scale = 1;          // Номинал (например, 1 для USD/EUR, 100 для RUB)
    double rate = 0.0;      // Официальный курс за scale единиц
    std::string date;       // Дата актуальности (YYYY-MM-DD)

    // Курс за 1 единицу валюты
    double unit_rate() const {
        return scale > 0 ? (rate / static_cast<double>(scale)) : rate;
    }
};

// Результат запроса курсов валют (с метаданными о кэше)
struct ExchangeRatesResult {
    std::vector<ExchangeRate> rates;
    std::string updated_at;
    bool from_cache = false;
    std::string warning;
};

// Абстрактный интерфейс провайдера курсов валют (для полиморфизма и тестирования)
class IRateProvider {
public:
    virtual ~IRateProvider() = default;
    virtual std::expected<std::vector<ExchangeRate>, AppError> fetch_rates() const = 0;
};

// Реализация провайдера для открытого API Нацбанка Республики Беларусь (api.nbrb.by)
class NbrbRateProvider : public IRateProvider {
public:
    std::expected<std::vector<ExchangeRate>, AppError> fetch_rates() const override;

    // Разбор JSON-ответа API НБРБ (вынесен в public для удобства модульного тестирования)
    static std::expected<std::vector<ExchangeRate>, AppError> parse_nbrb_json(const std::string& raw_json);
};

// Сервис управления курсами валют с кэшированием в памяти и на диске
class CurrencyRatesService {
private:
    std::unique_ptr<IRateProvider> provider;
    std::filesystem::path cache_path;
    std::vector<ExchangeRate> cached_rates;
    std::string cached_date;
    bool has_loaded_cache = false;

    void load_cache_from_disk();
    void save_cache_to_disk() const;

public:
    explicit CurrencyRatesService(
        std::unique_ptr<IRateProvider> provider,
        std::filesystem::path cache_path = "rates_cache.json");

    // Получение курсов: при ошибке сети возвращает последний сохраненный кэш
    std::expected<ExchangeRatesResult, AppError> get_rates(bool force_refresh = false);

    // Преобразование результата в JSON для передачи во фронтенд
    static json to_json(const ExchangeRatesResult& result);
};
