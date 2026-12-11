#include "presentation_images.h"

#include <huxerui/http.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>

namespace agentkit_preview {
namespace {
namespace kit = huxerui::agentkit;

constexpr std::size_t max_response = 12 * 1024 * 1024;
constexpr std::size_t max_error_bytes = 4 * 1024;

huxerui::Bytes DecodeImage(std::string_view encoded) {
  constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  if (encoded.empty() || encoded.size() % 4 != 0) throw std::invalid_argument("Invalid image encoding");
  huxerui::Bytes bytes;
  bytes.reserve(encoded.size() / 4 * 3);
  unsigned buffer = 0;
  int bits = 0;
  const auto padding = encoded.ends_with("==") ? 2U : encoded.ends_with("=") ? 1U : 0U;
  encoded.remove_suffix(padding);
  for (const auto character : encoded) {
    const auto value = alphabet.find(character);
    if (value == alphabet.npos) throw std::invalid_argument("Invalid image encoding");
    buffer = (buffer << 6) | static_cast<unsigned>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      bytes.push_back(static_cast<std::byte>((buffer >> bits) & 255));
    }
  }
  if (bits && (buffer & ((1U << bits) - 1U))) throw std::invalid_argument("Invalid image encoding");
  return bytes;
}

std::string ExtractErrorDetail(std::string_view body) {
  if (body.empty()) return {};
  const auto parsed = nlohmann::json::parse(body.begin(), body.end(), nullptr, false);
  std::string message;
  if (parsed.is_object()) {
    if (const auto err = parsed.find("error"); err != parsed.end()) {
      if (err->is_object() && err->contains("message") && err->at("message").is_string())
        message = err->at("message").get<std::string>();
      else if (err->is_string())
        message = err->get<std::string>();
    } else if (parsed.contains("message") && parsed.at("message").is_string()) {
      message = parsed.at("message").get<std::string>();
    }
  }
  if (message.empty()) {
    message.assign(body.substr(0, std::min<std::size_t>(body.size(), 200)));
  }
  for (char& ch : message) {
    if (ch == '\r' || ch == '\n') ch = ' ';
  }
  if (message.size() > 220) message.resize(220);
  return message;
}

huxerui::Task<std::optional<huxerui::Bytes>> ReadBoundedBody(
    huxerui::HttpResponse& response, std::size_t limit, std::stop_token stop) {
  huxerui::Bytes bytes;
  while (!stop.stop_requested()) {
    auto chunk = co_await response.Body().ReadAsync(std::min<std::size_t>(64 * 1024, limit - bytes.size() + 1));
    if (!chunk.Succeeded()) co_return std::nullopt;
    if (chunk.Value().empty()) co_return bytes;
    if (chunk.Value().size() > limit - bytes.size()) co_return std::nullopt;
    bytes.insert(bytes.end(), chunk.Value().begin(), chunk.Value().end());
  }
  co_return std::nullopt;
}

huxerui::ImageAsset ValidateDecodedImage(huxerui::Bytes raw) {
  auto image = huxerui::ImageAsset::FromEncoded(std::move(raw));
  if (!image.PixelWidth() || !image.PixelHeight() || image.PixelWidth() > 4096 || image.PixelHeight() > 4096 ||
      (image.MimeType() != "image/png" && image.MimeType() != "image/jpeg"))
    throw std::invalid_argument("Invalid image dimensions or format");
  return image;
}

} // namespace

kit::Async<huxerui::ImageAsset> GeneratePresentationImage(const PresentationImageModel& model,
    std::string prompt, bool portrait, std::stop_token stop) {
  using Result = kit::AgentResult<huxerui::ImageAsset>;
  const auto failed = [](kit::ErrorCode code, std::string message) {
    return Result::Failure({.code = code, .message = std::move(message)});
  };
  if (stop.stop_requested())
    co_return failed(kit::ErrorCode::AlreadyClosed, "Presentation illustration cancelled");
  huxerui::HttpClient http;
  auto url = model.base_url;
  while (url.ends_with('/')) url.pop_back();

  nlohmann::json primary{{"model", model.model}, {"prompt", prompt}, {"n", 1}};
  if (model.model.starts_with("gpt-image-")) {
    primary["size"] = portrait ? "1024x1536" : "1536x1024";
    primary["quality"] = "medium";
    primary["output_format"] = "jpeg";
  } else {
    primary["response_format"] = "b64_json";
  }
  // Minimal fallback for models/proxies that reject response_format or size/quality options with HTTP 400.
  nlohmann::json minimal{{"model", model.model}, {"prompt", std::move(prompt)}, {"n", 1}};

  std::string payload;
  int last_status = 0;
  std::string last_detail;
  const std::array<const nlohmann::json*, 2> attempts{&primary, &minimal};
  for (std::size_t attempt = 0; attempt < attempts.size(); ++attempt) {
    if (stop.stop_requested())
      co_return failed(kit::ErrorCode::AlreadyClosed, "Presentation illustration cancelled");
    huxerui::HttpRequest request{
        .url = url + "/images/generations",
        .method = huxerui::HttpMethod::Post,
        .headers = {{"Content-Type", "application/json"}},
        .body = huxerui::HttpBody(attempts[attempt]->dump()),
        .timeout = std::chrono::minutes(3),
        .max_response_bytes = max_response};
    if (!model.api_key.empty()) request.headers.push_back({"Authorization", "Bearer " + model.api_key});
    auto response = co_await http.SendAsync(std::move(request));
    if (stop.stop_requested()) co_return failed(kit::ErrorCode::AlreadyClosed, "Presentation illustration cancelled");
    if (!response.Succeeded()) co_return failed(kit::ErrorCode::ProviderFailure, "The image endpoint did not respond");
    last_status = response.Value().StatusCode();
    if (last_status != 200) {
      auto err_bytes = co_await ReadBoundedBody(response.Value(), max_error_bytes, stop);
      last_detail = err_bytes
          ? ExtractErrorDetail({reinterpret_cast<const char*>(err_bytes->data()), err_bytes->size()})
          : std::string{};
      if (last_status == 400 && attempt + 1 < attempts.size()) continue;
      auto msg = "The image endpoint returned HTTP " + std::to_string(last_status) + " for " + model.model;
      if (!last_detail.empty()) msg += ": " + last_detail;
      co_return failed(kit::ErrorCode::ProviderFailure, std::move(msg));
    }
    auto body = co_await ReadBoundedBody(response.Value(), max_response, stop);
    if (stop.stop_requested()) co_return failed(kit::ErrorCode::AlreadyClosed, "Presentation illustration cancelled");
    if (!body) co_return failed(kit::ErrorCode::ProviderFailure, "The generated image could not be downloaded");
    payload.assign(reinterpret_cast<const char*>(body->data()), body->size());
    break;
  }

  try {
    const auto reply = nlohmann::json::parse(payload);
    const auto& first = reply.at("data").at(0);
    if (first.contains("b64_json") && first.at("b64_json").is_string()) {
      const auto& encoded = first.at("b64_json").get_ref<const std::string&>();
      co_return Result::Success(ValidateDecodedImage(DecodeImage(encoded)));
    }
    if (first.contains("url") && first.at("url").is_string()) {
      const auto& image_url = first.at("url").get_ref<const std::string&>();
      if (image_url.starts_with("https://") || image_url.starts_with("http://")) {
        auto fetched = co_await http.SendAsync({
            .url = image_url, .timeout = std::chrono::minutes(1), .max_response_bytes = max_response});
        if (stop.stop_requested()) co_return failed(kit::ErrorCode::AlreadyClosed, "Presentation illustration cancelled");
        if (fetched.Succeeded() && fetched.Value().StatusCode() == 200) {
          auto raw = co_await ReadBoundedBody(fetched.Value(), max_response, stop);
          if (raw) co_return Result::Success(ValidateDecodedImage(std::move(*raw)));
        }
      }
    }
    throw std::invalid_argument("Missing b64_json or url in image response");
  } catch (const std::exception&) {
    co_return failed(kit::ErrorCode::ProviderFailure, "The image model did not return a supported PNG or JPEG");
  }
}

} // namespace agentkit_preview
