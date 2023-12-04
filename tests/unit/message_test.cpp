#include "domain/message.hpp"

#include <gtest/gtest.h>

#include <string>

#include "application/service_error.hpp"

namespace jazebeh {
namespace {

TEST(MessageTest, NormalizesOnlyIranianMobileNumbers) {
    EXPECT_EQ(normalize_iranian_recipient("+989121234567"), "989121234567");
    EXPECT_EQ(normalize_iranian_recipient("989121234567"), "989121234567");
    EXPECT_THROW(static_cast<void>(normalize_iranian_recipient("09121234567")), ServiceError);
    EXPECT_THROW(static_cast<void>(normalize_iranian_recipient("98121234567")), ServiceError);
}

TEST(MessageTest, CalculatesGsmAndUcs2Segments) {
    EXPECT_EQ(analyze_sms_body("short").segment_count, 1);
    EXPECT_EQ(analyze_sms_body(std::string(160, 'a')).segment_count, 1);
    EXPECT_EQ(analyze_sms_body(std::string(161, 'a')).segment_count, 2);
    EXPECT_EQ(analyze_sms_body(std::string(154, '^')).segment_count, 3);
    const auto persian = analyze_sms_body("سلام");
    EXPECT_EQ(persian.encoding, "ucs2");
    EXPECT_EQ(persian.character_count, 4);
    EXPECT_EQ(persian.segment_count, 1);
    std::string long_persian;
    for (int index = 0; index < 71; ++index) {
        long_persian += "س";
    }
    EXPECT_EQ(analyze_sms_body(long_persian).segment_count, 2);
}

TEST(MessageTest, RejectsInvalidUtf8OversizeAndEmoji) {
    EXPECT_THROW(static_cast<void>(analyze_sms_body("\xc0\x80")), ServiceError);
    EXPECT_THROW(static_cast<void>(analyze_sms_body(std::string(901, 'a'))), ServiceError);
    EXPECT_THROW(static_cast<void>(analyze_sms_body("hello 🚀")), ServiceError);
}

TEST(MessageTest, MapsProviderStatusesWithoutConfusingAcceptanceAndDelivery) {
    EXPECT_EQ(candoo_message_type("otp"), 1);
    EXPECT_EQ(candoo_message_type("advertising"), 5);
    EXPECT_EQ(normalize_provider_status("DELIVERED", 1), "delivered");
    EXPECT_EQ(normalize_provider_status("PENDING", 2), "delivery_pending");
    EXPECT_EQ(normalize_provider_status("REJECTED", 7), "provider_rejected");
    EXPECT_EQ(normalize_provider_status("NOT FOUND", -1), "delivery_pending");
    EXPECT_EQ(normalize_provider_status("ENQUEUED", 0), "delivery_pending");
    EXPECT_FALSE(normalize_provider_status("DELIVERED", 3).has_value());
    EXPECT_FALSE(normalize_provider_status("UNRECOGNIZED", 99).has_value());
    EXPECT_TRUE(refundable_terminal_status("blacklisted"));
    EXPECT_FALSE(refundable_terminal_status("delivery_pending"));
}

}  // namespace
}  // namespace jazebeh
