#include "finance_manager.h"
#include <algorithm>
#include <cmath>

namespace {

std::chrono::year_month current_year_month() {
    auto now = std::chrono::system_clock::now();
    std::chrono::year_month_day ymd{std::chrono::floor<std::chrono::days>(now)};
    return {ymd.year(), ymd.month()};
}

bool is_in_current_month(std::chrono::year_month_day date) {
    auto ym = current_year_month();
    return date.year() == ym.year() && date.month() == ym.month();
}

} // namespace


//конструктор. загружает данные из файла, строит индексы, проверяет регулярные расходы и пересчитывает бюджеты
Finance_manager::Finance_manager(std::filesystem::path data_path, std::unique_ptr<IRateProvider> rate_provider)
    : rates_service(
          std::move(rate_provider),
          data_path.has_parent_path() ? (data_path.parent_path() / "rates_cache.json") : std::filesystem::path("rates_cache.json")) {
    storage.set_filename(std::move(data_path));
    (void)storage.load(accounts, transactions, categories, budgets);
    rebuild_lookups();
    (void)check_the_regular_expense_date();
    recalculate_monthly_budgets();
}


//деструктор. сохраняет данные. не вызывает исключения
Finance_manager::~Finance_manager() noexcept {
    (void)save_data();
}


//обновление хэш таблиц
void Finance_manager::rebuild_lookups() {
    account_lookup.clear();
    for (const auto& a : accounts) {
        if (a) account_lookup[a->get_id()] = a.get();
    }
    category_lookup.clear();
    for (size_t i = 0; i < categories.size(); ++i) {
        category_lookup[categories[i].id] = i;
    }
}


//пересчет текущих трат по бюджетам строго за текущий месяц
void Finance_manager::recalculate_monthly_budgets() {
    for (auto& budget : budgets) {
        budget.set_current_amount(0.0);
    }

    for (const auto& t : transactions) {
        if (!t) continue;
        const std::string type = t->get_type();
        if (type != "expense" && type != "regular_expense") continue;
        if (!is_in_current_month(t->get_date())) continue;

        Account* acc = get_account_by_id(t->get_account_id());
        if (!acc || acc->get_currency() != Currency::BYN) continue;

        for (auto& budget : budgets) {
            if (budget.get_category().id == t->get_category_id()) {
                budget.update_amount(t->get_amount());
            }
        }
    }
}


//сохранение данных
std::expected<void, AppError> Finance_manager::save_data() noexcept {
    if (!is_dirty) return {};
    auto res = storage.save(accounts, transactions, categories, budgets);
    if (res) is_dirty = false;
    return res;
}


//возвращает вектор сырых указателей на счета
const std::vector<Account*> Finance_manager::get_accounts_raw() const {
    std::vector<Account*> res;
    res.reserve(accounts.size());
    for (const auto& a : accounts) res.push_back(a.get());
    return res;
}


//возвращает вектор сырых указателей на транзакции
const std::vector<Transaction*> Finance_manager::get_transactions_raw() const {
    std::vector<Transaction*> res;
    res.reserve(transactions.size());
    for (const auto& t : transactions) res.push_back(t.get());
    return res;
}


//добавление счета
std::expected<void, AppError> Finance_manager::add_account(std::unique_ptr<Account> account) {
    if (!account) return std::unexpected(AppError{ErrorCode::InvalidInput, "Передан пустой счёт"});
    account_lookup[account->get_id()] = account.get();
    accounts.push_back(std::move(account));
    is_dirty = true;
    return save_data();
}


//валидация и применение транзакции в памяти
std::expected<void, AppError> Finance_manager::apply_transaction_in_memory(std::unique_ptr<Transaction> transaction) {
    if (!transaction) {
        return std::unexpected(AppError{ErrorCode::InvalidInput, "Передана пустая транзакция"});
    }

    Transaction* raw_tx = transaction.get();
    const double amount = raw_tx->get_amount();
    if (std::isnan(amount) || std::isinf(amount) || amount <= 0.0) {
        return std::unexpected(AppError{ErrorCode::InvalidInput, "Сумма операции должна быть больше нуля"});
    }

    if (auto* trans = dynamic_cast<Transfer*>(raw_tx)) {
        if (trans->get_account_id() == trans->get_destination_id()) {
            return std::unexpected(AppError{ErrorCode::InvalidInput, "Счёт списания и счёт зачисления не могут совпадать"});
        }
        Account* src = get_account_by_id(trans->get_account_id());
        Account* dest = get_account_by_id(trans->get_destination_id());
        if (!src || !dest) {
            return std::unexpected(AppError{ErrorCode::NotFound, "Один из счетов для перевода не найден"});
        }
        if (src->get_currency() != dest->get_currency()) {
            return std::unexpected(AppError{ErrorCode::CurrencyMismatch, "Нельзя переводить между счетами с разными валютами"});
        }
        if (src->get_balance() < amount) {
            return std::unexpected(AppError{ErrorCode::InsufficientFunds, "Недостаточно средств на счёте"});
        }
        src->apply_transaction(*trans);
        dest->apply_transaction(*trans);
    } else {
        Account* acc = get_account_by_id(raw_tx->get_account_id());
        if (!acc) {
            return std::unexpected(AppError{ErrorCode::NotFound, "Счёт операции не найден"});
        }
        const std::string type = raw_tx->get_type();
        if (type == "expense" || type == "regular_expense") {
            if (acc->get_balance() < amount) {
                return std::unexpected(AppError{ErrorCode::InsufficientFunds, "Недостаточно средств на счёте"});
            }
        }
        acc->apply_transaction(*raw_tx);

        //обновление месячного лимита бюджета при расходе в валюте BYN за текущий месяц
        if ((type == "expense" || type == "regular_expense") &&
            acc->get_currency() == Currency::BYN &&
            is_in_current_month(raw_tx->get_date())) {
            unsigned category_id = raw_tx->get_category_id();
            for (auto& budget : budgets) {
                if (budget.get_category().id == category_id) {
                    budget.update_amount(amount);
                }
            }
        }
    }

    transactions.push_back(std::move(transaction));
    is_dirty = true;
    return {};
}


//добавление транзакции с сохранением на диск
std::expected<void, AppError> Finance_manager::add_transaction(std::unique_ptr<Transaction> transaction) {
    auto res = apply_transaction_in_memory(std::move(transaction));
    if (!res) return res;
    return save_data();
}


//добавление категории
std::expected<void, AppError> Finance_manager::add_category(const Category& category) {
    categories.push_back(category);
    category_lookup[category.id] = categories.size() - 1;
    is_dirty = true;
    return save_data();
}


//добавление лимита
std::expected<void, AppError> Finance_manager::add_budget(const Budget& budget) {
    for (const auto& existing : budgets) {
        if (existing.get_category().id == budget.get_category().id) {
            return std::unexpected(AppError{ErrorCode::InvalidInput, "Бюджет для этой категории уже установлен"});
        }
    }
    budgets.push_back(budget);
    recalculate_monthly_budgets();
    is_dirty = true;
    return save_data();
}


//поиск категории по айди
const Category & Finance_manager::get_category_by_id(unsigned id) const {
    auto it = category_lookup.find(id);
    if (it != category_lookup.end() && it->second < categories.size()) {
        return categories[it->second];
    }
    throw std::runtime_error("Category not found: " + std::to_string(id));
}


//поиск счета по айди
Account *Finance_manager::get_account_by_id(unsigned id) const {
    auto it = account_lookup.find(id);
    return (it != account_lookup.end()) ? it->second : nullptr;
}


//проверка даты регулярных расходов
std::expected<void, AppError> Finance_manager::check_the_regular_expense_date() {
    auto now = std::chrono::system_clock::now();
    std::chrono::year_month_day ymd{std::chrono::floor<std::chrono::days>(now)};
    std::vector<std::unique_ptr<Transaction>> to_add;

    unsigned max_id = 0;
    for (const auto& t : transactions) {
        if (t->get_id() > max_id) max_id = t->get_id();
    }

    for (auto& transaction : transactions) {
        if (auto regular = dynamic_cast<RegularExpense *>(transaction.get())) {
            while (regular->get_next_date() <= ymd) {
                unsigned new_id = ++max_id;
                auto new_expense = std::make_unique<Expense>(
                    new_id,
                    regular->get_amount(),
                    regular->get_next_date(),
                    regular->get_category_id(),
                    regular->get_account_id());
                to_add.push_back(std::move(new_expense));
                regular->update_next_date();
                is_dirty = true;
            }
        }
    }

    for (auto& t : to_add) {
        auto res = apply_transaction_in_memory(std::move(t));
        if (!res) {
            // Если на счете не хватило средств, не прерываем запуск, но сохраняем уже примененные изменения
            break;
        }
    }

    if (is_dirty) {
        return save_data();
    }
    return {};
}


//получение месячного отчета
json Finance_manager::get_monthly_report(std::chrono::year_month_day from, std::chrono::year_month_day to) const {
    auto txs = get_transactions_raw();
    auto accs = get_accounts_raw();
    MonthlyReport report(txs, accs, categories, from, to);
    return report.generate();
}


//получение отчета по категориям
json Finance_manager::get_category_report(std::chrono::year_month_day from, std::chrono::year_month_day to) const {
    auto txs = get_transactions_raw();
    auto accs = get_accounts_raw();
    CategoryReport report(txs, accs, categories, from, to);
    return report.generate();
}


//получение годового отчета
json Finance_manager::get_yearly_report(int year) const {
    auto txs = get_transactions_raw();
    auto accs = get_accounts_raw();
    YearlyReport report(txs, accs, year);
    return report.generate();
}


//получение курсов валют НБРБ
json Finance_manager::get_exchange_rates(bool force_refresh) {
    auto res = rates_service.get_rates(force_refresh);
    if (!res) {
        return json{{"error", res.error().message}};
    }
    return CurrencyRatesService::to_json(*res);
}


//удаление счета
std::expected<void, AppError> Finance_manager::remove_account(unsigned id) {
    auto it_acc = std::find_if(accounts.begin(), accounts.end(), [id](const auto& a) {
        return a->get_id() == id;
    });
    if (it_acc == accounts.end()) {
        return std::unexpected(AppError{ErrorCode::NotFound, "Счёт с ID " + std::to_string(id) + " не найден"});
    }

    const Currency acc_currency = (*it_acc)->get_currency();

    for (const auto& t : transactions) {
        if (auto* trans = dynamic_cast<Transfer*>(t.get())) {
            if (trans->get_account_id() == id && trans->get_destination_id() != id) {
                if (Account* dest = get_account_by_id(trans->get_destination_id())) {
                    Expense rollback(0, trans->get_amount(), trans->get_date(), 0, 0);
                    dest->apply_transaction(rollback);
                }
            }
            else if (trans->get_destination_id() == id && trans->get_account_id() != id) {
                if (Account* src = get_account_by_id(trans->get_account_id())) {
                    Income rollback(0, trans->get_amount(), trans->get_date(), 0, 0);
                    src->apply_transaction(rollback);
                }
            }
        }
        else if (t->get_account_id() == id) {
            if ((t->get_type() == "expense" || t->get_type() == "regular_expense") &&
                acc_currency == Currency::BYN &&
                is_in_current_month(t->get_date())) {
                for (auto& budget : budgets) {
                    if (budget.get_category().id == t->get_category_id()) {
                        budget.update_amount(-t->get_amount());
                    }
                }
            }
        }
    }

    std::erase_if(transactions, [id](const auto& t) {
        if (t->get_account_id() == id) return true;
        if (auto* trans = dynamic_cast<Transfer*>(t.get())) {
            if (trans->get_destination_id() == id) return true;
        }
        return false;
    });

    account_lookup.erase(id);
    accounts.erase(it_acc);

    is_dirty = true;
    return save_data();
}


//удаление категории
std::expected<void, AppError> Finance_manager::remove_category(unsigned id) {
    for (const auto& t : transactions) {
        if (t->get_type() != "transfer" && t->get_category_id() == id) {
            if (Account* acc = get_account_by_id(t->get_account_id())) {
                if (t->get_type() == "expense" || t->get_type() == "regular_expense") {
                    Income rev(0, t->get_amount(), t->get_date(), 0, 0);
                    acc->apply_transaction(rev);
                } else if (t->get_type() == "income") {
                    Expense rev(0, t->get_amount(), t->get_date(), 0, 0);
                    acc->apply_transaction(rev);
                }
            }
        }
    }

    std::erase_if(transactions, [id](const auto& t) {
        return t->get_type() != "transfer" && t->get_category_id() == id;
    });

    std::erase_if(budgets, [id](const auto& b) {
        return b.get_category().id == id;
    });

    std::erase_if(categories, [id](const auto& c) {
        return c.id == id;
    });

    category_lookup.clear();
    for (size_t i = 0; i < categories.size(); ++i) {
        category_lookup[categories[i].id] = i;
    }

    is_dirty = true;
    return save_data();
}


//удаление лимита
std::expected<void, AppError> Finance_manager::remove_budget(unsigned id) {
    std::erase_if(budgets, [id](const auto& b) {
        return b.get_category().id == id;
    });
    is_dirty = true;
    return save_data();
}


//удаление транзакции
std::expected<void, AppError> Finance_manager::remove_transaction(unsigned id) {
    bool found = false;
    for (auto it = transactions.begin(); it != transactions.end(); ++it) {
        if ((*it)->get_id() == id) {
            Transaction* tx = it->get();
            if (auto* transfer = dynamic_cast<Transfer*>(tx)) {
                try {
                    Account* src = get_account_by_id(transfer->get_account_id());
                    Account* dest = get_account_by_id(transfer->get_destination_id());
                    Income reversal_income(0, tx->get_amount(), tx->get_date(), 0, 0);
                    if (src) src->apply_transaction(reversal_income);
                    Expense reversal_expense(0, tx->get_amount(), tx->get_date(), 0, 0);
                    if (dest) dest->apply_transaction(reversal_expense);
                } catch (...) {}
            }
            else {
                try {
                    Account* acc = get_account_by_id(tx->get_account_id());
                    if (acc) {
                        if (tx->get_type() == "expense" || tx->get_type() == "regular_expense") {
                            Income reversal_income(0, tx->get_amount(), tx->get_date(), 0, 0);
                            acc->apply_transaction(reversal_income);
                            if (acc->get_currency() == Currency::BYN && is_in_current_month(tx->get_date())) {
                                for (auto& budget : budgets) {
                                    if (budget.get_category().id == tx->get_category_id()) {
                                        budget.update_amount(-tx->get_amount());
                                    }
                                }
                            }
                        }
                        else if (tx->get_type() == "income") {
                            Expense reversal_expense(0, tx->get_amount(), tx->get_date(), 0, 0);
                            acc->apply_transaction(reversal_expense);
                        }
                    }
                } catch (...) {}
            }
            transactions.erase(it);
            found = true;
            break;
        }
    }
    if (!found) {
        return std::unexpected(AppError{ErrorCode::NotFound, "Транзакция с ID " + std::to_string(id) + " не найдена"});
    }
    is_dirty = true;
    return save_data();
}


//редактирование лимита
std::expected<void, AppError> Finance_manager::edit_budget(unsigned id, double new_limit) {
    bool found = false;
    for (auto &budget : budgets) {
        if (budget.get_category().id == id) {
            budget.set_limit(new_limit);
            found = true;
            break;
        }
    }
    if (!found) {
        return std::unexpected(AppError{ErrorCode::NotFound, "Бюджет для категории " + std::to_string(id) + " не найден"});
    }
    is_dirty = true;
    return save_data();
}


//редактирование счета
std::expected<void, AppError> Finance_manager::edit_account(unsigned id, const std::string& name, double balance, Currency currency,
                                                            const std::string& last_four_digits, double goal_amount,
                                                            std::chrono::year_month_day deadline) {
    Account* edit_acc = get_account_by_id(id);
    if (!edit_acc) {
        return std::unexpected(AppError{ErrorCode::NotFound, "Счёт с ID " + std::to_string(id) + " не найден"});
    }
    edit_acc->set_name(name);
    edit_acc->set_balance(balance);
    edit_acc->set_currency(currency);
    if (auto* edit_bank = dynamic_cast<BankAccount*>(edit_acc)) {
        edit_bank->set_last_four_digits(last_four_digits);
    } else if (auto* edit_savings = dynamic_cast<SavingsAccount*>(edit_acc)) {
        edit_savings->set_goal_amount(goal_amount);
        edit_savings->set_deadline(deadline);
    }
    is_dirty = true;
    return save_data();
}
