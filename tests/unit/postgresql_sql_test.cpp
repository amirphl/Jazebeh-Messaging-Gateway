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

TEST(PostgreSqlPlaceholderTest, PreservesCommentsAndDollarQuotedBodies) {
    EXPECT_EQ(postgresql_placeholders("SELECT ? -- ?\n, $$?$$, $tag$'$?$tag$, ? /* ? */"),
              "SELECT $1 -- ?\n, $$?$$, $tag$'$?$tag$, $2 /* ? */");
}

}  // namespace
}  // namespace jazebeh
