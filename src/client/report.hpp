#pragma once
#include "../core/database.hpp"

namespace iris::client {
std::string render_report(analysis::Database &db, const std::string &incident, bool markdown, bool compact = false);
}
