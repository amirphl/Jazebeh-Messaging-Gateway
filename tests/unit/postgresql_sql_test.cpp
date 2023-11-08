#include <gtest/gtest.h>

#include "adapters/postgresql.hpp"

namespace jazebeh {
namespace {

TEST(PostgreSqlPlaceholderTest, ProducesNativeOrderedPlaceholdersOutsideQuotes) {
    EXPECT_EQ(postgresql_placeholders("SELECT ?, '?', \"?\", 'it''s ?', ?"),
              "SELECT $1, '?', \"?\", 'it''s ?', $2");
    EXPECT_EQ(postgresql_placeholders("SET TRANSACTION ISOLATION LEVEL READ COMMITTED"),
              "SET TRANSACTION ISOLATION LEVEL READ COMMITTED");
}

}  // namespace
}  // namespace jazebeh
