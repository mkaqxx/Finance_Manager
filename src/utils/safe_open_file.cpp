#include "safe_open_file.h"

std::expected<std::ifstream, AppError> open_in_file(const std::filesystem::path& file_name) {
    std::ifstream ifs(file_name);
    if (!ifs.is_open()) { //если файл не открыт - возвращается ошибка
        return std::unexpected(AppError{ErrorCode::IoError, "Не удалось открыть файл для чтения: " + file_name.string()});
    }
    return ifs;
}

std::expected<std::ofstream, AppError> open_out_file(const std::filesystem::path& file_name) {
    std::ofstream ofs(file_name);
    if (!ofs.is_open()) { //если файл не открыт - возвращается ошибка
        return std::unexpected(AppError{ErrorCode::IoError, "Не удалось открыть файл для записи: " + file_name.string()});
    }
    return ofs;
}