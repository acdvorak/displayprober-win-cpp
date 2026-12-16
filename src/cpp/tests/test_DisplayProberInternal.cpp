#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

#include "DisplayProberInternal.h"

namespace {

constexpr std::size_t kEdidBaseBlockSize = 128;
constexpr std::size_t kSerialDescriptorOffset = 72;
constexpr std::size_t kNameDescriptorOffset = 90;
constexpr std::size_t kDataDescriptorOffset = 108;
constexpr char kTestMonitorPath[] =
    R"(\\?\DISPLAY#DELF023#5&21e6c3e1&0&UID5243152#{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7})";
constexpr char kTestEdidHash[] =
    "acd_edid:sha256="
    "efd1793532ffbc6a582bb8ed1e7d18d97d6df6308bafabcd8f9283926fb4264c";
constexpr char kTestEdidBase64[] =
    "AP///////wAQrCPwAAAAAAEjAQSlMx14Cu6Ro1RMmSYPUFQAAAABAQEBAQEBAQEBAQEB"
    "AQEBAjqAGHE4LUBYLEUA/h8RAAAeAAAA/wBTRVItNDIgIAogICAgAAAA/ABEZXNrIExD"
    "RAogICAgAAAA/gBCT0FSRCBSRVYgQjQyANM=";

Bytes MakeTestEdid() {
  // clang-format off
  return {
      // Base-block header, DEL, little-endian product 0xF023, zero serial.
      0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
      0x10, 0xAC, 0x23, 0xF0, 0x00, 0x00, 0x00, 0x00,
      // Manufacture date, EDID 1.4, display parameters and chromaticity.
      0x01, 0x23, 0x01, 0x04, 0xA5, 0x33, 0x1D, 0x78, 0x0A,
      0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54,
      // Unused established and standard timings.
      0x00, 0x00, 0x00,
      0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
      0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
      // Preferred 1920x1080 timing.
      0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40, 0x58,
      0x2C, 0x45, 0x00, 0xFE, 0x1F, 0x11, 0x00, 0x00, 0x1E,
      // Serial, name, and data text descriptors.
      0x00, 0x00, 0x00, 0xFF, 0x00,
      'S', 'E', 'R', '-', '4', '2', ' ', ' ', '\n', ' ', ' ', ' ', ' ',
      0x00, 0x00, 0x00, 0xFC, 0x00,
      'D', 'e', 's', 'k', ' ', 'L', 'C', 'D', '\n', ' ', ' ', ' ', ' ',
      0x00, 0x00, 0x00, 0xFE, 0x00,
      'B', 'O', 'A', 'R', 'D', ' ', 'R', 'E', 'V', ' ', 'B', '4', '2',
      0x00, 0xD3,  // Extension count and checksum.
  };
  // clang-format on
}

void UpdateEdidChecksum(Bytes& edid) {
  const auto checksum = edid.begin() + kEdidBaseBlockSize - 1;
  *checksum = static_cast<std::uint8_t>(
      0u - std::accumulate(edid.begin(), checksum, 0u));
}

}  // namespace

TEST_CASE("TryToExtractShortLivedIdentifier accepts known forms") {
  CHECK(dp::internal::TryToExtractShortLivedIdentifier(R"(\\.\DISPLAY1)") ==
        "DISPLAY1");
  CHECK(dp::internal::TryToExtractShortLivedIdentifier("DISPLAY") == "DISPLAY");
  CHECK(dp::internal::TryToExtractShortLivedIdentifier("WinDisc") == "WinDisc");
  CHECK(
      dp::internal::TryToExtractShortLivedIdentifier("not-a-display").empty());
}

TEST_CASE("TryToExtractEdid7DigitIdentifier extracts valid IDs") {
  CHECK(dp::internal::TryToExtractEdid7DigitIdentifier(
            R"(DISPLAY\SAM73A5\5&21e6c3e1&0&UID5243153_0)") == "SAM73A5");
  CHECK(
      dp::internal::TryToExtractEdid7DigitIdentifier(
          R"(\\?\DISPLAY#DELF023#5&21e6c3e1&0&UID5243152#{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7})") ==
      "DELF023");
  CHECK(dp::internal::TryToExtractEdid7DigitIdentifier(R"(DISPLAY\BAD$123\5&x)")
            .empty());
  CHECK(dp::internal::TryToExtractEdid7DigitIdentifier(R"(DISPLAY\SHORT\5&x)")
            .empty());
}

TEST_CASE("BuildPrimaryPortKey builds deterministic key") {
  ccd::CcdDisplayConfig ccd{};
  ccd.adapter_instance_id =
      R"(PCI\VEN_10DE&DEV_2684&SUBSYS_16E110DE&REV_A1\4&2A5F5B12&0&0008)";
  ccd.target_path_id = 42;

  CHECK(dp::internal::BuildPrimaryPortKey(ccd) ==
        R"(acd_ppk:gpu_id=PCI\VEN_10DE&DEV_2684&SUBSYS_16E110DE&REV_A1\4&)"
        "2A5F5B12&0&0008;tp_id=0x0000002A");

  ccd.adapter_instance_id.reset();
  ccd.adapter_device_path = R"(\\?\pci#ven_10de#device-path)";
  CHECK(dp::internal::BuildPrimaryPortKey(ccd) ==
        R"(acd_ppk:gpu_id=\\?\pci#ven_10de#device-path;tp_id=0x0000002A)");
}

TEST_CASE("BuildEdidParsedKey requires all parts and normalizes VID") {
  json::WinEdidInfo edid{};
  edid.manufacturer_vid = "sam";
  edid.product_code_id = 0x23;
  edid.serial_number_id = 1;

  CHECK(dp::internal::BuildEdidParsedKey(edid, std::nullopt) ==
        "acd_edid:vid=SAM;pid=0x0023;sn=0x00000001");

  edid.serial_number_id = std::nullopt;
  CHECK(dp::internal::BuildEdidParsedKey(edid, std::nullopt).empty());

  edid.serial_number_id = 0;
  CHECK(dp::internal::BuildEdidParsedKey(edid, std::nullopt).empty());
}

TEST_CASE("PopulateEdidFields uses raw EDID when WMI is unavailable") {
  json::WinDisplay display{};

  const auto hash = dp::internal::PopulateEdidFields(display, kTestMonitorPath,
                                                     MakeTestEdid());

  CHECK(hash == kTestEdidHash);
  REQUIRE(display.edid_info.has_value());
  const auto& edid = *display.edid_info;
  CHECK(edid.monitor_device_path == kTestMonitorPath);
  CHECK(edid.wmi_join_key == R"(DISPLAY\DELF023\5&21e6c3e1&0&UID5243152)");
  CHECK(edid.edid_bytes_base64 == kTestEdidBase64);
  CHECK(edid.manufacturer_vid == "DEL");
  CHECK(edid.product_code_id == 0xF023);
  CHECK_FALSE(edid.serial_number_id.has_value());
  CHECK(edid.user_friendly_name == "Desk LCD");
  CHECK(display.edid_data_string == "BOARD REV B42");
  CHECK(display.monitor_serial_string == "SER-42");
  CHECK(display.edid_parsed_key == "acd_edid:vid=DEL;pid=0xF023;ss=SER-42");
}

TEST_CASE("PopulateEdidFields accepts NUL and space padding after a serial") {
  auto bytes = MakeTestEdid();
  bytes[kSerialDescriptorOffset + 11] = '\0';  // Immediately after SER-42.
  bytes[kSerialDescriptorOffset + 13] = '\0';  // Replace the line feed.
  UpdateEdidChecksum(bytes);

  json::WinDisplay display{};
  CHECK(dp::internal::PopulateEdidFields(display, kTestMonitorPath, bytes)
            .has_value());
  REQUIRE(display.edid_info.has_value());
  CHECK_FALSE(display.edid_info->serial_number_id.has_value());
  CHECK(display.monitor_serial_string == "SER-42");
  CHECK(display.edid_parsed_key == "acd_edid:vid=DEL;pid=0xF023;ss=SER-42");
}

TEST_CASE("EDID CP437 text survives JSON serialization as UTF-8") {
  auto bytes = MakeTestEdid();
  SUBCASE("EDID 1.3") {
    bytes[19] = 3;
    bytes[20] = 0x80;  // Digital input without EDID 1.4 interface flags.
  }
  SUBCASE("EDID 1.4") { bytes[19] = 4; }

  bytes[kSerialDescriptorOffset + 10] = 0x82;  // CP437 e with acute accent.
  bytes[kSerialDescriptorOffset + 11] = 0xFF;  // CP437 nonbreaking space.
  UpdateEdidChecksum(bytes);

  json::WinDisplay display{};
  REQUIRE(dp::internal::PopulateEdidFields(display, kTestMonitorPath, bytes)
              .has_value());
  const auto output = json::json::parse(json::json(display).dump());
  CHECK(output.at("monitor_serial_string") == "SER-4\xC3\xA9");
  CHECK(output.at("edid_parsed_key") ==
        "acd_edid:vid=DEL;pid=0xF023;ss=SER-4\xC3\xA9");
}

TEST_CASE("An EDID serial descriptor containing only padding has no ID") {
  auto bytes = MakeTestEdid();
  std::fill_n(bytes.begin() + kSerialDescriptorOffset + 5, 13, 0xFF);
  UpdateEdidChecksum(bytes);

  json::WinDisplay display{};
  REQUIRE(dp::internal::PopulateEdidFields(display, kTestMonitorPath, bytes)
              .has_value());
  REQUIRE(display.edid_info.has_value());
  CHECK_FALSE(display.edid_info->serial_number_id.has_value());
  CHECK_FALSE(display.monitor_serial_string.has_value());
  CHECK_FALSE(display.edid_parsed_key.has_value());
}

TEST_CASE(
    "PopulateEdidFields uses raw identity and preserves other WMI fields") {
  auto bytes = MakeTestEdid();
  bytes[12] = 0x67;
  bytes[13] = 0x45;
  bytes[14] = 0x23;
  bytes[15] = 0x81;
  UpdateEdidChecksum(bytes);

  json::WinDisplay display{};
  auto& wmi = display.edid_info.emplace();
  wmi.manufacturer_vid = "SAM";
  wmi.product_code_id = 0x7345;
  wmi.serial_number_id = 7;
  wmi.user_friendly_name = "WMI name";
  wmi.max_horizontal_image_size_mm = 510;

  dp::internal::PopulateEdidFields(display, kTestMonitorPath, bytes);

  REQUIRE(display.edid_info.has_value());
  const auto& edid = *display.edid_info;
  CHECK(edid.manufacturer_vid == "DEL");
  CHECK(edid.product_code_id == 0xF023);
  CHECK(edid.serial_number_id == 0x81234567u);
  CHECK(edid.user_friendly_name == "WMI name");
  CHECK(edid.max_horizontal_image_size_mm == 510);
  CHECK(display.edid_parsed_key ==
        "acd_edid:vid=DEL;pid=0xF023;sn=0x81234567;ss=SER-42");
}

TEST_CASE("PopulateEdidFields can use WMI identity without raw EDID") {
  json::WinDisplay display{};
  auto& wmi = display.edid_info.emplace();
  wmi.manufacturer_vid = "DEL";
  wmi.product_code_id = 0xF023;
  wmi.serial_number_id = 1;

  CHECK_FALSE(
      dp::internal::PopulateEdidFields(display, kTestMonitorPath, std::nullopt)
          .has_value());
  CHECK(display.edid_parsed_key == "acd_edid:vid=DEL;pid=0xF023;sn=0x00000001");
}

TEST_CASE("PopulateEdidFields retains invalid raw bytes without deriving IDs") {
  auto bytes = MakeTestEdid();
  SUBCASE("short base block") { bytes.resize(kEdidBaseBlockSize - 1); }
  SUBCASE("invalid header with a valid checksum") {
    bytes[0] = 0x01;
    UpdateEdidChecksum(bytes);
  }
  SUBCASE("invalid checksum") { bytes.back() ^= 0x01; }

  json::WinDisplay display{};
  CHECK_FALSE(dp::internal::PopulateEdidFields(display, kTestMonitorPath, bytes)
                  .has_value());
  REQUIRE(display.edid_info.has_value());
  CHECK(display.edid_info->edid_bytes_base64.has_value());
  CHECK_FALSE(display.edid_info->manufacturer_vid.has_value());
  CHECK_FALSE(display.edid_parsed_key.has_value());
  CHECK_FALSE(display.monitor_serial_string.has_value());
}

TEST_CASE("ParseEdidStrings ignores invalid descriptor headers and text") {
  auto bytes = MakeTestEdid();
  SUBCASE("nonzero reserved byte in serial descriptor") {
    bytes[kSerialDescriptorOffset + 4] = 0x01;
  }
  SUBCASE("NUL inside serial text") {
    bytes[kSerialDescriptorOffset + 7] = '\0';
  }

  bytes[kNameDescriptorOffset + 5] = 0x7F;
  bytes[kDataDescriptorOffset + 5] = 0x01;
  UpdateEdidChecksum(bytes);

  json::WinDisplay display{};
  CHECK(dp::internal::PopulateEdidFields(display, kTestMonitorPath, bytes)
            .has_value());
  REQUIRE(display.edid_info.has_value());
  CHECK_FALSE(display.monitor_serial_string.has_value());
  CHECK_FALSE(display.edid_info->user_friendly_name.has_value());
  CHECK_FALSE(display.edid_data_string.has_value());
  CHECK_FALSE(display.edid_parsed_key.has_value());
}

TEST_CASE("BuildEdidHashKey hashes only the first 128 bytes") {
  auto bytes = MakeTestEdid();
  CHECK(dp::internal::BuildEdidHashKey(bytes) == kTestEdidHash);

  bytes.resize(kEdidBaseBlockSize * 2, 0x5A);
  CHECK(dp::internal::BuildEdidHashKey(bytes) == kTestEdidHash);

  bytes.resize(kEdidBaseBlockSize - 1);
  CHECK(dp::internal::BuildEdidHashKey(bytes).empty());
}

TEST_CASE("BuildLocationPortKey needs a target and an adapter location") {
  json::WinDisplay display{};
  display.target_path_id = 42;
  auto& adapters = display.setup_api_devices.emplace_back().adapters;
  adapters.emplace_back();
  CHECK(dp::internal::BuildLocationPortKey(display).empty());

  adapters.emplace_back().location_paths =
      std::vector<std::string>{"PCIROOT(0)#PCI(0100)", "PCIROOT(0)#PCI(0200)"};
  CHECK(dp::internal::BuildLocationPortKey(display) ==
        "acd_lpk:loc=PCIROOT(0)#PCI(0100);tp_id=0x0000002A");

  display.target_path_id.reset();
  CHECK(dp::internal::BuildLocationPortKey(display).empty());
}

TEST_CASE("Stable ID groups serialize candidates in priority order") {
  json::WinDisplay display{};
  display.primary_port_key = "primary";
  display.monitor_path_key = "monitor";
  display.edid_parsed_key = "parsed";

  dp::internal::PopulateStableKeyFields(display, "hash", "location");

  const json::json output = display;
  const auto expected = json::json::parse(R"({
    "port_independent": [
      {"key": "parsed", "source": "edid_parsed_key"},
      {"key": "hash", "source": "edid_hash_key"}
    ],
    "port_specific": [
      {"key": "location", "source": "location_port_key"},
      {"key": "primary", "source": "primary_port_key"},
      {"key": "monitor", "source": "monitor_path_key"}
    ]
  })");
  REQUIRE(output.contains("stable_ids"));
  CHECK(output.at("stable_ids") == expected);
}

TEST_CASE("PopulateStableKeyFields applies priority and dedupes") {
  json::WinDisplay display{};
  display.primary_port_key = "ppk";
  display.monitor_path_key = "mpk";
  display.edid_parsed_key = "edk";

  dp::internal::PopulateStableKeyFields(display, std::nullopt, std::nullopt);

  REQUIRE(display.stable_id.has_value());
  CHECK(*display.stable_id == "ppk");
  REQUIRE(display.stable_id_source.has_value());
  CHECK(*display.stable_id_source == json::WinStableIdSource::PRIMARY_PORT_KEY);
  REQUIRE(display.stable_id_candidates.has_value());
  REQUIRE(display.stable_id_candidates->size() == 3);
  CHECK((*display.stable_id_candidates)[0] == "ppk");
  CHECK((*display.stable_id_candidates)[1] == "mpk");
  CHECK((*display.stable_id_candidates)[2] == "edk");

  json::WinDisplay deduped{};
  deduped.primary_port_key = "same";
  deduped.monitor_path_key = "same";
  deduped.edid_parsed_key = "other";

  dp::internal::PopulateStableKeyFields(deduped, std::nullopt, std::nullopt);

  REQUIRE(deduped.stable_id_candidates.has_value());
  REQUIRE(deduped.stable_id_candidates->size() == 2);
  CHECK((*deduped.stable_id_candidates)[0] == "same");
  CHECK((*deduped.stable_id_candidates)[1] == "other");
}
