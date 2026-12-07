#include <gtest/gtest.h>
#include "core/exchange_rates.h"
#include <filesystem>

// Мок-провайдер курсов валют (демонстрация полиморфизма и DI)
class MockRateProvider : public IRateProvider {
public:
    bool should_fail = false;
    int call_count = 0;
    std::vector<ExchangeRate> mock_rates{
        {"USD", 1, 3.2500, "2026-11-24"},
        {"EUR", 1, 3.4800, "2026-11-24"},
        {"RUB", 100, 3.3100, "2026-11-24"}
    };

    std::expected<std::vector<ExchangeRate>, AppError> fetch_rates() const override {
        const_cast<MockRateProvider*>(this)->call_count++;
        if (should_fail) {
            return std::unexpected(AppError{ErrorCode::IoError, "Сеть недоступна"});
        }
        return mock_rates;
    }
};

class ExchangeRatesTest : public ::testing::Test {
protected:
    std::filesystem::path cache_file = "test_rates_cache.json";

    void SetUp() override {
        std::error_code ec;
        std::filesystem::remove(cache_file, ec);
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove(cache_file, ec);
    }
};

TEST_F(ExchangeRatesTest, ParseNbrbJsonExtractsTargetCurrenciesAndScale) {
    const std::string sample = R"([
        {"Cur_ID": 431, "Date": "2026-11-24T00:00:00", "Cur_Abbreviation": "USD", "Cur_Scale": 1, "Cur_Name": "Доллар США", "Cur_OfficialRate": 3.2512},
        {"Cur_ID": 451, "Date": "2026-11-24T00:00:00", "Cur_Abbreviation": "EUR", "Cur_Scale": 1, "Cur_Name": "Евро", "Cur_OfficialRate": 3.4890},
        {"Cur_ID": 456, "Date": "2026-11-24T00:00:00", "Cur_Abbreviation": "RUB", "Cur_Scale": 100, "Cur_Name": "Российский рубль", "Cur_OfficialRate": 3.3150},
        {"Cur_ID": 452, "Date": "2026-11-24T00:00:00", "Cur_Abbreviation": "PLN", "Cur_Scale": 10, "Cur_Name": "Злотый", "Cur_OfficialRate": 8.0500}
    ])";

    auto parsed = NbrbRateProvider::parse_nbrb_json(sample);
    ASSERT_TRUE(parsed.has_value());
    ASSERT_EQ(parsed->size(), 3u);

    EXPECT_EQ((*parsed)[0].code, "USD");
    EXPECT_EQ((*parsed)[0].scale, 1);
    EXPECT_DOUBLE_EQ((*parsed)[0].unit_rate(), 3.2512);
    EXPECT_EQ((*parsed)[0].date, "2026-11-24");

    EXPECT_EQ((*parsed)[1].code, "EUR");

    EXPECT_EQ((*parsed)[2].code, "RUB");
    EXPECT_EQ((*parsed)[2].scale, 100);
    EXPECT_DOUBLE_EQ((*parsed)[2].rate, 3.3150);
    EXPECT_NEAR((*parsed)[2].unit_rate(), 0.03315, 1e-6);
}

TEST_F(ExchangeRatesTest, ServiceCachesToDiskAndFallsBackOnNetworkError) {
    auto provider = std::make_unique<MockRateProvider>();
    MockRateProvider* raw_provider = provider.get();

    CurrencyRatesService service(std::move(provider), cache_file);

    // Первый запрос — успешная загрузка
    auto first = service.get_rates(true);
    ASSERT_TRUE(first.has_value());
    EXPECT_FALSE(first->from_cache);
    EXPECT_EQ(first->rates.size(), 3u);
    EXPECT_EQ(raw_provider->call_count, 1);
    EXPECT_TRUE(std::filesystem::exists(cache_file));

    // Второй запрос при падении сети с force_refresh=true — должен вернуть кэш с warning
    raw_provider->should_fail = true;
    auto fallback = service.get_rates(true);
    ASSERT_TRUE(fallback.has_value());
    EXPECT_TRUE(fallback->from_cache);
    EXPECT_FALSE(fallback->warning.empty());
    EXPECT_EQ(fallback->rates.size(), 3u);
}

TEST_F(ExchangeRatesTest, ServiceReturnsErrorWhenNoCacheAndNetworkFails) {
    auto provider = std::make_unique<MockRateProvider>();
    provider->should_fail = true;

    CurrencyRatesService service(std::move(provider), cache_file);
    auto res = service.get_rates(true);

    EXPECT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code, ErrorCode::IoError);
}
