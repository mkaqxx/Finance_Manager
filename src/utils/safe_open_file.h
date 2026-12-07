#pragma once
#include <expected>
#include <filesystem>
#include <fstream>
#include "error.h"

std::expected<std::ifstream, AppError> open_in_file(const std::filesystem::path& file_name);
std::expected<std::ofstream, AppError> open_out_file(const std::filesystem::path& file_name);