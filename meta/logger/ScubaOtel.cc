#include "ScubaOtel.h"
#include <folly/json.h>
#include <folly/dynamic.h>
#include <folly/Unicode.h>
#include <iostream>

const std::string schema_url{"https://opentelemetry.io/schemas/1.2.0"};

namespace otlp      = ::opentelemetry::exporter::otlp;
namespace logs_sdk  = ::opentelemetry::sdk::logs;
namespace logs      = ::opentelemetry::logs;
namespace nostd     = opentelemetry::v1::nostd;

static std::unordered_map<std::string, ScubaData> tableNameToScubaData;

namespace {

nostd::shared_ptr<opentelemetry::context::RuntimeContextStorage> gStorage;

std::string getOtelEndpointFromEnv() {
  const char* endpoint = std::getenv("OTEL_EXPORTER_OTLP_ENDPOINT");
  if (endpoint == nullptr) {
    return "http://localhost:4318/v1";
  }
  std::string str(endpoint);
  // Check if string ends with "v1" manually
  if (str.size() >= 2 && str.substr(str.size() - 2) == "v1") {
    return str;
  }
  return fmt::format("{}/v1", str);
}
}

void initLoggerProvider() {
  otlp::OtlpHttpLogRecordExporterOptions expOptions;
  expOptions.url = fmt::format("{}/logs", getOtelEndpointFromEnv());
  expOptions.content_type = otlp::HttpRequestContentType::kBinary;
  expOptions.ssl_insecure_skip_verify = true;
  auto exporter = otlp::OtlpHttpLogRecordExporterFactory::Create(expOptions);
  auto processor = logs_sdk::SimpleLogRecordProcessorFactory::Create(std::move(exporter));

  std::shared_ptr<logs_sdk::LoggerProvider> loggerProvider(
      logs_sdk::LoggerProviderFactory::Create(std::move(processor)));

  const std::shared_ptr<logs::LoggerProvider> &apiProvider = loggerProvider;
  logs::Provider::SetLoggerProvider(apiProvider);
  gStorage = nostd::shared_ptr<opentelemetry::context::ThreadLocalContextStorage>(new opentelemetry::context::ThreadLocalContextStorage());
  opentelemetry::context::RuntimeContext::SetRuntimeContextStorage(gStorage);
}

ScubaData::ScubaData(folly::StringPiece dataset) {
  // Exporter sends the logs out to the backend.
  auto loggerProvider = logs::Provider::GetLoggerProvider();
  tableName_ = fmt::format("fair_{}", dataset);
  logger_ = loggerProvider->GetLogger(
      "ncclx",
      "ncclx",
      "1.0.0",
      schema_url,
      {{"fb.scuba.table", tableName_}});
  // Whold a reference to the global reference to avoid it being destroyed.
  storage_ = opentelemetry::context::RuntimeContext::GetConstRuntimeContextStorage();
}

size_t ScubaData::addSample(const std::string& dataset,
      std::unordered_map<std::string, std::string> normalMap,
      std::unordered_map<std::string, int64_t> intMap,
      std::unordered_map<std::string, double> doubleMap) {
  auto sample = logger_->CreateLogRecord();
  for (const auto& [key, value] : normalMap) {
    sample->SetAttribute(key, value);
  }
  for (const auto& [key, value] : intMap) {
    sample->SetAttribute(key, value);
  }
  for (const auto& [key, value] : doubleMap) {
    sample->SetAttribute(key, value);
  }
  logger_->EmitLogRecord(std::move(sample));
  return 1;
}

static std::vector<nostd::string_view> dynamicToVector(const folly::dynamic& dyn) {
  std::vector<nostd::string_view> vec;
  if (dyn.isArray()) {
    vec.reserve(dyn.size());
    for (const auto& elem : dyn) {
      vec.emplace_back(elem.getString());
    }
  }
  return vec;
}

// Helper function to ensure string contains valid UTF-8
// Invalid UTF-8 sequences are replaced with replacement character
static std::string sanitizeUtf8(const std::string& input) {
  std::string result;
  result.reserve(input.size());

  for (size_t i = 0; i < input.size(); ) {
    unsigned char c = static_cast<unsigned char>(input[i]);

    // Single-byte character (0xxxxxxx)
    if (c <= 0x7F) {
      result.push_back(static_cast<char>(c));
      i++;
    }
    // Two-byte character (110xxxxx 10xxxxxx)
    else if ((c & 0xE0) == 0xC0 && i + 1 < input.size() &&
             (static_cast<unsigned char>(input[i + 1]) & 0xC0) == 0x80) {
      result.append(input, i, 2);
      i += 2;
    }
    // Three-byte character (1110xxxx 10xxxxxx 10xxxxxx)
    else if ((c & 0xF0) == 0xE0 && i + 2 < input.size() &&
             (static_cast<unsigned char>(input[i + 1]) & 0xC0) == 0x80 &&
             (static_cast<unsigned char>(input[i + 2]) & 0xC0) == 0x80) {
      result.append(input, i, 3);
      i += 3;
    }
    // Four-byte character (11110xxx 10xxxxxx 10xxxxxx 10xxxxxx)
    else if ((c & 0xF8) == 0xF0 && i + 3 < input.size() &&
             (static_cast<unsigned char>(input[i + 1]) & 0xC0) == 0x80 &&
             (static_cast<unsigned char>(input[i + 2]) & 0xC0) == 0x80 &&
             (static_cast<unsigned char>(input[i + 3]) & 0xC0) == 0x80) {
      result.append(input, i, 4);
      i += 4;
    }
    // Invalid UTF-8 sequence - replace with U+FFFD (replacement character)
    else {
      result.append("\xEF\xBF\xBD"); // UTF-8 encoding of U+FFFD
      i++;
    }
  }

  return result;
}

size_t ScubaData::addRawData(
      const std::string& dataset,
      const std::string& message,
      folly::Optional<std::chrono::milliseconds> timeout) {
  auto sample = logger_->CreateLogRecord();
  try {
    folly::dynamic dyn = folly::parseJson(message);
    for (auto& pair: dyn["normal"].items()) {
      // Sanitize string values to ensure valid UTF-8
      std::string value = pair.second.asString();
      sample->SetAttribute(pair.first.asString(), sanitizeUtf8(value));
    }
    for (auto& pair: dyn["int"].items()) {
      sample->SetAttribute(pair.first.asString(), pair.second.asInt());
    }
    for (auto& pair: dyn["double"].items()) {
      sample->SetAttribute(pair.first.asString(), pair.second.asDouble());
    }
    std::unordered_map<std::string, std::vector<nostd::string_view>> normVecMap;
    for (auto& pair: dyn["normvector"].items()) {
      normVecMap.insert_or_assign(pair.first.asString(), dynamicToVector(pair.second));
    }
    for (const auto& [key, value] : normVecMap) {
      sample->SetAttribute(key, value);
    }
    std::unordered_map<std::string, std::vector<nostd::string_view>> tagVecMap;
    for (auto& pair: dyn["tags"].items()) {
      tagVecMap.insert_or_assign(pair.first.asString(), dynamicToVector(pair.second));
    }
    for (const auto& [key, value] : tagVecMap) {
      sample->SetAttribute(key, value);
    }
    logger_->EmitLogRecord(std::move(sample));
  } catch (const std::exception& e) {
    std::cerr << "Error parsing JSON: " << e.what() << '\n';
  }
  return 1;
}
