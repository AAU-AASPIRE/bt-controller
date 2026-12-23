// The controller's small helpers: identifiers in AAS API paths, and the configuration's ${VAR} expansion.

#include <gtest/gtest.h>

#include <cstdlib>

#include "controller_config.h"
#include "utils.h"

TEST(Base64url, EncodesWithoutPadding)
{
    EXPECT_EQ(bt_utils::base64urlEncode(""), "");
    EXPECT_EQ(bt_utils::base64urlEncode("f"), "Zg");
    EXPECT_EQ(bt_utils::base64urlEncode("fo"), "Zm8");
    EXPECT_EQ(bt_utils::base64urlEncode("foo"), "Zm9v");
    EXPECT_EQ(bt_utils::base64urlEncode("foobar"), "Zm9vYmFy");
}

TEST(Base64url, UsesTheUrlAlphabet)
{
    // "\xfb\xff\xbf" is "+/+/" in standard base64
    EXPECT_EQ(bt_utils::base64urlEncode("\xfb\xff\xbf\xfb\xff\xbf"), "-_-_-_-_");
    EXPECT_EQ(bt_utils::base64urlEncode("https://smartproductionlab.aau.dk/aas/FillingModule"),
              "aHR0cHM6Ly9zbWFydHByb2R1Y3Rpb25sYWIuYWF1LmRrL2Fhcy9GaWxsaW5nTW9kdWxl");
}

TEST(Base64, DecodesBothAlphabetsPaddedOrNot)
{
    EXPECT_EQ(bt_utils::base64Decode("Zm9vYmFy"), "foobar");
    EXPECT_EQ(bt_utils::base64Decode("Zm8="), "fo");
    EXPECT_EQ(bt_utils::base64Decode("Zm8"), "fo");
    EXPECT_EQ(bt_utils::base64Decode("-_-_"), "\xfb\xff\xbf");
    EXPECT_EQ(bt_utils::base64Decode("+/+/"), "\xfb\xff\xbf");
    EXPECT_THROW(bt_utils::base64Decode("not*base64"), std::invalid_argument);
    const std::string text = "function call(subjects, properties)\n  return {}\nend\n";
    EXPECT_EQ(bt_utils::base64Decode(bt_utils::base64urlEncode(text)), text);
}

TEST(Sha256, KnownVectors)
{
    EXPECT_EQ(bt_utils::sha256Hex(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(bt_utils::sha256Hex("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_EQ(bt_utils::sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    EXPECT_EQ(bt_utils::sha256Hex(std::string(1000, 'a')),
              "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
}

TEST(ExpandEnvVars, SubstitutesSetVariablesAndDefaults)
{
    ::setenv("BT_TEST_HOST", "basyx", 1);
    ::unsetenv("BT_TEST_PORT");
    EXPECT_EQ(expandEnvVars("http://${BT_TEST_HOST:-aas-env}:${BT_TEST_PORT:-8081}/x"), "http://basyx:8081/x");
    EXPECT_EQ(expandEnvVars("${BT_TEST_PORT}"), "");
    EXPECT_EQ(expandEnvVars("no variables"), "no variables");
}

TEST(ExpandEnvVars, RepeatedVariable)
{
    ::setenv("BT_TEST_HOST", "h", 1);
    EXPECT_EQ(expandEnvVars("${BT_TEST_HOST}/${BT_TEST_HOST}"), "h/h");
}
