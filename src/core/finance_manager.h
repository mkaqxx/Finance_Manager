#pragma once
#include "storage.h"
#include "report.h"
#include "exchange_rates.h"
#include <filesystem>
#include <vector>
#include <unordered_map>
#include "../json.hpp"
#include <memory>
using json = nlohmann::json;


//центральный класс-обертка, управляющий всей системой
class Finance_manager {
private:
    //массивы счетов, транзакций, категорий и лимитов
    std::vector<std::unique_ptr<Account>> accounts;
    std::vector<std::unique_ptr<Transaction>> transactions;
    std::vector<Category> categories;
    std::vector<Budget> budgets;

    //объект управления хранилищем
    Storage storage;

    //сервис получения курсов валют НБРБ
    CurrencyRatesService rates_service;

    //хэш-таблицы для моментального поиска счета и категории
    std::unordered_map<unsigned, Account*> account_lookup;
    std::unordered_map<unsigned, size_t> category_lookup;

    //флаг, что нужно сохранить данные
    bool is_dirty = false;

    //метод для обновления хэш-таблиц
    void rebuild_lookups();

    //пересчет текущих трат по бюджетам строго за текущий календарный месяц
    void recalculate_monthly_budgets();

    //применение транзакции к состоянию в памяти без немедленной записи на диск
    std::expected<void, AppError> apply_transaction_in_memory(std::unique_ptr<Transaction> transaction);

    public:
    //сохранение. в случае ошибки возвращает ее код, а не бросает исключение.
    std::expected<void, AppError> save_data() noexcept;

    //конструктор и деструктор
    explicit Finance_manager(
        std::filesystem::path data_path = "data.json",
        std::unique_ptr<IRateProvider> rate_provider = std::make_unique<NbrbRateProvider>());
    ~Finance_manager() noexcept; //тег, что не будет исключений про сохранении

    //для RAII. удаление копирующих конструктора и оператора
    Finance_manager(const Finance_manager&) = delete;
    Finance_manager& operator=(const Finance_manager&) = delete;

    //Перемещающие конструкторы
    Finance_manager(Finance_manager&&) noexcept = default;
    Finance_manager& operator=(Finance_manager&&) noexcept = default;

    //добавление объектов
    std::expected<void, AppError> add_transaction(std::unique_ptr<Transaction> transaction);
    std::expected<void, AppError> add_account(std::unique_ptr<Account> account);
    std::expected<void, AppError> add_category(const Category& category);
    std::expected<void, AppError> add_budget(const Budget& budget);


    //геттеры сырых указателей для отчетов
    const std::vector<Account*> get_accounts_raw() const;
    const std::vector<Transaction*> get_transactions_raw() const;
    const std::vector<Category>& get_categories() const { return categories; }
    const std::vector<Budget>& get_budgets() const { return budgets; }

    //поиск категории и счета по айди
    const Category &get_category_by_id( unsigned id) const;
    Account *get_account_by_id( unsigned id) const;

    //проверка даты регулярных расходов и добавление операций
    std::expected<void, AppError> check_the_regular_expense_date();

    //получение отчетов
    json get_monthly_report(std::chrono::year_month_day from, std::chrono::year_month_day to) const;
    json get_category_report(std::chrono::year_month_day from, std::chrono::year_month_day to) const;
    json get_yearly_report(int year) const;

    //получение курсов валют НБРБ
    json get_exchange_rates(bool force_refresh = false);

    //удаление объектов
    std::expected<void, AppError> remove_account(unsigned id);
    std::expected<void, AppError> remove_transaction(unsigned id);
    std::expected<void, AppError> remove_category(unsigned id);
    std::expected<void, AppError> remove_budget(unsigned id);

    //редактирование объектов
    std::expected<void, AppError> edit_budget(unsigned id, double new_limit);
    std::expected<void, AppError> edit_account(unsigned id, const std::string& name, double balance, Currency currency,
                                              const std::string& last_four_digits, double goal_amount,
                                              std::chrono::year_month_day deadline);
};
