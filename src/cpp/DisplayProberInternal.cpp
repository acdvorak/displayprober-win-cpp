#include "DisplayProberInternal.h"

#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <numeric>
#include <utility>
#include <vector>

#include "StringUtils.h"
#include "WmiMonitorInternal.h"

namespace dp::internal {

namespace {

constexpr std::size_t kEdidBaseBlockSize = 128;
constexpr std::size_t kEdidDescriptorTextSize = 13;
constexpr std::array<std::uint8_t, 8> kEdidHeader = {
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
};

bool HasValidEdidBaseBlock(const Bytes& bytes) {
  if (bytes.size() < kEdidBaseBlockSize ||
      !std::equal(kEdidHeader.begin(), kEdidHeader.end(), bytes.begin())) {
    return false;
  }
  const auto checksum =
      std::accumulate(bytes.begin(), bytes.begin() + kEdidBaseBlockSize, 0u);
  return checksum % 256 == 0;
}

std::optional<std::string> ReadEdidManufacturer(const Bytes& bytes) {
  const auto encoded = (static_cast<unsigned>(bytes[8]) << 8) | bytes[9];
  if ((encoded & 0x8000) != 0) {
    return std::nullopt;
  }

  std::string manufacturer;
  for (const unsigned shift : {10u, 5u, 0u}) {
    const auto letter = (encoded >> shift) & 0x1F;
    if (letter < 1 || letter > 26) {
      return std::nullopt;
    }
    manufacturer.push_back(static_cast<char>('A' + letter - 1));
  }
  return manufacturer;
}

std::string DecodeEdidText(std::string_view text) {
  // Some displays use NULs or CP437 nonbreaking spaces as padding.
  constexpr std::string_view kTextPadding(" \0\xFF", 3);
  text = text.substr(0, text.find('\n'));
  const auto last_character = text.find_last_not_of(kTextPadding);
  if (last_character == std::string_view::npos) {
    return {};
  }
  text = text.substr(0, last_character + 1);

  bool needs_conversion = false;
  for (const unsigned char ch : text) {
    if (ch < 0x20 || ch == 0x7F) {
      return {};
    }
    needs_conversion = needs_conversion || ch > 0x7F;
  }
  if (!needs_conversion) {
    return std::string(text);
  }

  std::array<wchar_t, kEdidDescriptorTextSize> wide_text{};
  const int length =
      MultiByteToWideChar(437, 0, text.data(), static_cast<int>(text.size()),
                          wide_text.data(), static_cast<int>(wide_text.size()));
  return WideToUtf8(
      std::wstring_view(wide_text.data(), static_cast<std::size_t>(length)));
}

}  // namespace

std::string TryToExtractShortLivedIdentifier(std::string_view input) {
  constexpr std::string_view kPrefix = R"(\\.\)";
  if (StartsWith(input, kPrefix)) {
    input.remove_prefix(kPrefix.size());
  }

  if (input == "WinDisc" || StartsWith(input, "DISPLAY")) {
    return std::string(input);
  }

  return "";
}

std::string TryToExtractEdid7DigitIdentifier(std::string_view input) {
  auto is_valid_edid_id = [](const std::string_view value) {
    if (value.size() != 7) {
      return false;
    }

    for (const char ch : value) {
      const bool is_digit = (ch >= '0' && ch <= '9');
      const bool is_upper = (ch >= 'A' && ch <= 'Z');
      const bool is_lower = (ch >= 'a' && ch <= 'z');
      if (!is_digit && !is_upper && !is_lower) {
        return false;
      }
    }

    return true;
  };

  constexpr std::string_view kBackslashPrefix = R"(DISPLAY\)";
  if (StartsWith(input, kBackslashPrefix)) {
    const std::size_t begin = kBackslashPrefix.size();
    const std::size_t end = input.find('\\', begin);
    if (end != std::string_view::npos) {
      const std::string_view candidate = input.substr(begin, end - begin);
      if (is_valid_edid_id(candidate)) {
        return std::string(candidate);
      }
    }
  }

  constexpr std::string_view kHashPrefix = R"(\\?\DISPLAY#)";
  if (StartsWith(input, kHashPrefix)) {
    const std::size_t begin = kHashPrefix.size();
    const std::size_t end = input.find('#', begin);
    if (end != std::string_view::npos) {
      const std::string_view candidate = input.substr(begin, end - begin);
      if (is_valid_edid_id(candidate)) {
        return std::string(candidate);
      }
    }
  }

  return "";
}

std::string BuildPrimaryPortKey(const ccd::CcdDisplayConfig& display) {
  const std::string gpu_identity =
      HasValue(display.adapter_instance_id)
          ? *display.adapter_instance_id
          : display.adapter_device_path.value_or("");
  if (gpu_identity.empty()) {
    return {};
  }

  auto tpid = "0x" + IntsToHex(display.target_path_id);

  return "acd_ppk:gpu_id=" + gpu_identity + ";tp_id=" + tpid;
}

std::string BuildMonitorPathKey(const DevicePath& monitor_device_path) {
  if (monitor_device_path.empty()) {
    return {};
  }

  return "acd_mpk:mdp=" + monitor_device_path;
}

std::string BuildEdidParsedKey(
    const std::optional<json::WinEdidInfo>& edid_info,
    const std::optional<std::string>& monitor_serial_string) {
  if (!edid_info) {
    return {};
  }

  const auto& edid = *edid_info;
  if (!edid.manufacturer_vid || !edid.product_code_id) {
    return {};
  }

  auto vid = ToUpperAscii(*edid.manufacturer_vid);
  if (vid.size() != 3 || !std::all_of(vid.begin(), vid.end(), [](char ch) {
        return ch >= 'A' && ch <= 'Z';
      })) {
    return {};
  }

  auto pid = "0x" + IntsToHex(u16(*edid.product_code_id));

  std::string result = "acd_edid:vid=" + vid + ";pid=" + pid;

  bool has_serial = false;
  if (edid.serial_number_id && *edid.serial_number_id != 0) {
    auto sn = "0x" + IntsToHex(u32(*edid.serial_number_id));
    result += ";sn=" + sn;
    has_serial = true;
  }

  if (monitor_serial_string && !monitor_serial_string->empty()) {
    result += ";ss=" + *monitor_serial_string;
    has_serial = true;
  }

  if (!has_serial) {
    return {};
  }

  return result;
}

std::string BuildLocationPortKey(const json::WinDisplay& json_obj) {
  if (!json_obj.target_path_id) {
    return {};
  }

  std::string location;
  for (const auto& catalog : json_obj.setup_api_devices) {
    for (const auto& adapter : catalog.adapters) {
      if (adapter.location_paths && !adapter.location_paths->empty()) {
        location = adapter.location_paths->front();
        break;
      }
    }
    if (!location.empty()) break;
  }

  if (location.empty()) {
    return {};
  }

  auto tpid = "0x" + IntsToHex(*json_obj.target_path_id);
  return "acd_lpk:loc=" + location + ";tp_id=" + tpid;
}

std::string BuildEdidHashKey(const std::vector<std::uint8_t>& edid_bytes) {
  if (edid_bytes.size() < kEdidBaseBlockSize) {
    return {};
  }

  HCRYPTPROV hProv = 0;
  HCRYPTHASH hHash = 0;
  std::string result;

  if (CryptAcquireContextW(&hProv, nullptr, nullptr, PROV_RSA_AES,
                           CRYPT_VERIFYCONTEXT)) {
    if (CryptCreateHash(hProv, CALG_SHA_256, 0, 0, &hHash)) {
      if (CryptHashData(hHash, edid_bytes.data(), kEdidBaseBlockSize, 0)) {
        DWORD hash_len = 0;
        DWORD hash_len_size = sizeof(DWORD);
        if (CryptGetHashParam(hHash, HP_HASHSIZE,
                              reinterpret_cast<BYTE*>(&hash_len),
                              &hash_len_size, 0)) {
          std::vector<BYTE> hash(hash_len);
          if (CryptGetHashParam(hHash, HP_HASHVAL, hash.data(), &hash_len, 0)) {
            auto hex = BytesToHexUpper(hash.data(), hash.size());
            for (char& ch : hex) {
              ch = static_cast<char>(
                  std::tolower(static_cast<unsigned char>(ch)));
            }
            result = "acd_edid:sha256=" + hex;
          }
        }
      }
      CryptDestroyHash(hHash);
    }
    CryptReleaseContext(hProv, 0);
  }

  return result;
}

// The caller validates the base block and initializes display.edid_info.
static void ParseEdidStrings(const Bytes& edid_bytes,
                             json::WinDisplay& display) {
  constexpr std::size_t kDescriptorOffsets[] = {54, 72, 90, 108};
  for (const auto offset : kDescriptorOffsets) {
    const auto* descriptor = edid_bytes.data() + offset;
    const auto tag = descriptor[3];
    if (descriptor[0] != 0 || descriptor[1] != 0 || descriptor[2] != 0 ||
        descriptor[4] != 0 || (tag != 0xFF && tag != 0xFC && tag != 0xFE)) {
      continue;
    }

    auto decoded_text = DecodeEdidText(
        std::string_view(reinterpret_cast<const char*>(descriptor + 5),
                         kEdidDescriptorTextSize));
    if (decoded_text.empty()) {
      continue;
    }

    switch (tag) {
      case 0xFF:
        if (!HasValue(display.monitor_serial_string)) {
          display.monitor_serial_string = std::move(decoded_text);
        }
        break;
      case 0xFC:
        if (!HasValue(display.edid_info->user_friendly_name)) {
          display.edid_info->user_friendly_name = std::move(decoded_text);
        }
        break;
      case 0xFE:
        if (!HasValue(display.edid_data_string)) {
          display.edid_data_string = std::move(decoded_text);
        }
        break;
    }
  }
}

std::optional<std::string> PopulateEdidFields(
    json::WinDisplay& display, const DevicePath& monitor_device_path,
    const std::optional<Bytes>& edid_bytes) {
  std::string hash_key;
  if (edid_bytes && !edid_bytes->empty()) {
    if (!display.edid_info) {
      auto& info = display.edid_info.emplace();
      info.monitor_device_path = monitor_device_path;
      info.wmi_join_key =
          wmi::internal::NormalizeJoinKeyFromDevicePath(monitor_device_path);
    }

    auto& info = *display.edid_info;
    const auto& bytes = *edid_bytes;
    info.edid_bytes_base64 = Base64Encode(bytes);
    if (HasValidEdidBaseBlock(bytes)) {
      // The base block defines identity even if WMI supplied different values.
      info.manufacturer_vid = ReadEdidManufacturer(bytes);
      info.product_code_id = static_cast<std::uint16_t>(
          (static_cast<unsigned>(bytes[11]) << 8) | bytes[10]);
      const auto serial = (static_cast<std::uint32_t>(bytes[15]) << 24) |
                          (static_cast<std::uint32_t>(bytes[14]) << 16) |
                          (static_cast<std::uint32_t>(bytes[13]) << 8) |
                          bytes[12];
      info.serial_number_id =
          serial == 0 ? std::nullopt : std::optional(serial);
      ParseEdidStrings(bytes, display);
      hash_key = BuildEdidHashKey(bytes);
    }
  }

  auto parsed_key =
      BuildEdidParsedKey(display.edid_info, display.monitor_serial_string);
  if (parsed_key.empty()) {
    display.edid_parsed_key.reset();
  } else {
    display.edid_parsed_key = std::move(parsed_key);
  }

  if (hash_key.empty()) {
    return std::nullopt;
  }
  return hash_key;
}

void PopulateStableKeyFields(
    json::WinDisplay& json_obj, const std::optional<std::string>& edid_hash_key,
    const std::optional<std::string>& location_port_key) {
  json::WinStableIds stable_ids;

  auto add_port_independent = [&](const std::optional<std::string>& key,
                                  json::WinStableIdSource source) {
    if (key && !key->empty()) {
      stable_ids.port_independent.push_back({*key, source});
    }
  };

  auto add_port_specific = [&](const std::optional<std::string>& key,
                               json::WinStableIdSource source) {
    if (key && !key->empty()) {
      stable_ids.port_specific.push_back({*key, source});
    }
  };

  add_port_independent(json_obj.edid_parsed_key,
                       json::WinStableIdSource::EDID_PARSED_KEY);
  add_port_independent(edid_hash_key, json::WinStableIdSource::EDID_HASH_KEY);

  add_port_specific(location_port_key,
                    json::WinStableIdSource::LOCATION_PORT_KEY);
  add_port_specific(json_obj.primary_port_key,
                    json::WinStableIdSource::PRIMARY_PORT_KEY);
  add_port_specific(json_obj.monitor_path_key,
                    json::WinStableIdSource::MONITOR_PATH_KEY);

  json_obj.stable_ids = stable_ids;

  // Backward compatibility fields
  std::vector<std::string> candidates;

  auto push_unique = [&candidates](const std::optional<std::string>& key) {
    if (!key || key->empty()) {
      return;
    }

    for (const auto& existing : candidates) {
      if (existing == *key) {
        return;
      }
    }

    candidates.push_back(*key);
  };

  // Same order as before for flat list compatibility: primary_port,
  // monitor_path, edid
  push_unique(json_obj.primary_port_key);
  push_unique(json_obj.monitor_path_key);
  push_unique(json_obj.edid_parsed_key);

  if (candidates.empty()) {
    return;
  }

  json_obj.stable_id_candidates = candidates;
  json_obj.stable_id = candidates.front();

  auto ppk = json_obj.primary_port_key.value_or("");
  if (!ppk.empty() && ppk == candidates[0]) {
    json_obj.stable_id_source = json::WinStableIdSource::PRIMARY_PORT_KEY;
    return;
  }

  auto mpk = json_obj.monitor_path_key.value_or("");
  if (!mpk.empty() && mpk == candidates[0]) {
    json_obj.stable_id_source = json::WinStableIdSource::MONITOR_PATH_KEY;
    return;
  }

  auto edk = json_obj.edid_parsed_key.value_or("");
  if (!edk.empty() && edk == candidates[0]) {
    json_obj.stable_id_source = json::WinStableIdSource::EDID_PARSED_KEY;
  }
}

bool RectHasZeroWidthOrHeight(std::optional<RECT> rect) {
  if (!rect) {
    return false;
  }
  auto& r = *rect;
  if (r.top == 0 && r.bottom == 0) {
    return true;
  }
  if (r.left == 0 && r.right == 0) {
    return true;
  }
  return false;
}

}  // namespace dp::internal
