#pragma once

/// @file
/// @brief Pluggable web search and page fetch interfaces, built-in HttpClient providers,
/// and AgentRuntime tool factories.
///
/// Applications can use the built-in cross-platform HttpClient providers (Brave, Tavily,
/// SearXNG, HTTP page fetch) or implement WebSearchProvider / WebFetchProvider directly
/// for custom crawlers, browser scrapers, or private enterprise search backends.

#include <huxerui/agentkit/tool.h>
#include <huxerui/http.h>

#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace huxerui::agentkit {

/// @brief Standard tool ID for web search.
inline const ToolId WebSearchTool{"web_search"};
/// @brief Standard tool ID for web page reading.
inline const ToolId WebFetchTool{"web_fetch"};
/// @brief Standard custom content block type for structured web source citations.
inline const ContentTypeRef WebSourcesContent{{"agentkit.web.sources"}, 1};

/// @brief Request passed to a WebSearchProvider.
struct WebSearchRequest {
  /// Search query string (1..400 UTF-8 bytes).
  std::string query;
  /// Maximum number of results requested ([1, 10]).
  unsigned max_results = 5;
  /// Optional domain allowlist (host suffixes, e.g. "docs.python.org").
  std::vector<std::string> allowed_domains;
  /// Optional domain blocklist.
  std::vector<std::string> blocked_domains;
  /// Optional BCP-47 language hint (e.g. "zh-CN", "en").
  std::optional<std::string> language;
  /// Optional freshness hint ("day", "week", "month", "year").
  std::optional<std::string> freshness;
  /// Cancellation token for the in-flight search.
  std::stop_token stop;
};

/// @brief One structured search result item.
struct WebSearchItem {
  /// Cleaned page title.
  std::string title;
  /// Absolute HTTP or HTTPS URL.
  std::string url;
  /// Short plain-text excerpt or description.
  std::string snippet;
  /// Display host or site name derived from url when omitted.
  std::string source_name;
  /// Optional publication date string when reported by the backend.
  std::optional<std::string> published_at;
};

/// @brief Structured response returned by a WebSearchProvider.
struct WebSearchResponse {
  /// Executed query string.
  std::string query;
  /// Ordered search results.
  std::vector<WebSearchItem> results;
  /// Provider identifier (e.g. "brave", "tavily", "searxng", or custom name).
  std::string provider;
};

/// @brief Pluggable backend interface for web search (APIs, self-hosted engines, or custom crawlers).
class WebSearchProvider {
public:
  virtual ~WebSearchProvider() = default;

  /// Stable short identifier of this search provider.
  virtual std::string_view Name() const = 0;

  /// Executes one search query asynchronously.
  virtual Async<WebSearchResponse> SearchAsync(WebSearchRequest request) = 0;
};

/// @brief Desired output representation when reading a web page.
enum class WebFetchFormat {
  /// Plain text with markup stripped.
  PlainText,
  /// Compact Markdown preserving headings, lists, links, and code blocks.
  Markdown,
  /// Unconverted text payload (still UTF-8 cleaned and size-bounded).
  Raw,
};

/// @brief Request passed to a WebFetchProvider.
struct WebFetchRequest {
  /// Absolute HTTP or HTTPS URL to fetch.
  std::string url;
  /// Desired content extraction format.
  WebFetchFormat format = WebFetchFormat::Markdown;
  /// Maximum UTF-8 bytes returned in content.
  std::size_t max_chars = 32000;
  /// Cancellation token for the in-flight fetch.
  std::stop_token stop;
};

/// @brief Structured response returned by a WebFetchProvider.
struct WebFetchResponse {
  /// Requested URL.
  std::string url;
  /// Final URL after any allowed redirects.
  std::string final_url;
  /// HTTP status code (or 200 for custom non-HTTP backends).
  int status_code = 200;
  /// Response MIME type (without parameters), when known.
  std::string content_type;
  /// Extracted page title, when available.
  std::string title;
  /// Extracted content in the requested format.
  std::string content;
  /// Whether the response body or extracted text was truncated to stay within bounds.
  bool truncated = false;
};

/// @brief Pluggable backend interface for fetching and extracting web pages (HTTP, browser/WebView, or scraper).
class WebFetchProvider {
public:
  virtual ~WebFetchProvider() = default;

  /// Stable short identifier of this fetch provider.
  virtual std::string_view Name() const = 0;

  /// Fetches and extracts one web page asynchronously.
  virtual Async<WebFetchResponse> FetchAsync(WebFetchRequest request) = 0;
};

/// @brief Wraps a custom search callback (such as a crawler or intranet search service) as a WebSearchProvider.
std::shared_ptr<WebSearchProvider> MakeCustomWebSearchProvider(
    std::string name, std::function<Async<WebSearchResponse>(WebSearchRequest)> search);

/// @brief Wraps a custom fetch callback (such as a browser renderer or scraper) as a WebFetchProvider.
std::shared_ptr<WebFetchProvider> MakeCustomWebFetchProvider(
    std::string name, std::function<Async<WebFetchResponse>(WebFetchRequest)> fetch);

/// @brief Options for the built-in Brave Search HTTP provider.
struct BraveWebSearchOptions {
  /// Brave Search API endpoint or compatible HTTPS endpoint.
  std::string endpoint = "https://api.search.brave.com/res/v1/web/search";
  /// Asynchronous API key provider (sent via X-Subscription-Token).
  std::function<Async<std::string>()> api_key;
  /// Overall request timeout.
  Duration timeout{20000};
};

/// @brief Options for the built-in Tavily Search HTTP provider.
struct TavilyWebSearchOptions {
  /// Tavily Search API endpoint.
  std::string endpoint = "https://api.tavily.com/search";
  /// Asynchronous API key provider.
  std::function<Async<std::string>()> api_key;
  /// Overall request timeout.
  Duration timeout{25000};
};

/// @brief Options for the built-in SearXNG JSON search HTTP provider.
struct SearxngWebSearchOptions {
  /// SearXNG search endpoint (e.g. "https://search.example.com/search").
  std::string endpoint;
  /// Optional asynchronous Bearer token provider.
  std::function<Async<std::string>()> api_key;
  /// Overall request timeout.
  Duration timeout{20000};
};

/// @brief Options for the built-in cross-platform HTTP web page fetch provider.
struct HttpWebFetchOptions {
  /// Overall request timeout.
  Duration timeout{25000};
  /// Maximum response body size in bytes read from the server.
  std::uint64_t max_response_bytes = 2U << 20;
  /// Default maximum extracted text size in bytes.
  std::size_t max_output_chars = 32000;
  /// Redirect policy. Manual rejects 3xx responses so callers can re-authorize redirect destinations.
  HttpRedirectPolicy redirect_policy = HttpRedirectPolicy::Manual;
  /// Optional host URL validation hook (e.g. for SSRF / private network blocking).
  std::function<AgentResult<void>(std::string_view url)> validate_url;
};

/// @brief Creates a cross-platform Brave Search provider backed by huxerui::HttpClient.
std::shared_ptr<WebSearchProvider> MakeBraveWebSearchProvider(
    BraveWebSearchOptions options, std::shared_ptr<huxerui::HttpClient> client = {});

/// @brief Creates a cross-platform Tavily Search provider backed by huxerui::HttpClient.
std::shared_ptr<WebSearchProvider> MakeTavilyWebSearchProvider(
    TavilyWebSearchOptions options, std::shared_ptr<huxerui::HttpClient> client = {});

/// @brief Creates a cross-platform SearXNG Search provider backed by huxerui::HttpClient.
std::shared_ptr<WebSearchProvider> MakeSearxngWebSearchProvider(
    SearxngWebSearchOptions options, std::shared_ptr<huxerui::HttpClient> client = {});

/// @brief Creates a cross-platform HTTP page fetch provider backed by huxerui::HttpClient.
std::shared_ptr<WebFetchProvider> MakeHttpWebFetchProvider(
    HttpWebFetchOptions options = {}, std::shared_ptr<huxerui::HttpClient> client = {});

/// @brief Returns the JSON Schema for WebSourcesContent custom blocks.
JsonSchema WebSourcesContentSchema();

/// @brief Options for registering web_search and web_fetch tools with AgentRuntime.
struct WebToolsOptions {
  /// Dynamic search provider resolver; called on each prepare/execute so host settings hot-reload cleanly.
  std::function<std::shared_ptr<WebSearchProvider>()> search_provider;
  /// Dynamic fetch provider resolver; defaults to MakeHttpWebFetchProvider() when unset.
  std::function<std::shared_ptr<WebFetchProvider>()> fetch_provider;
  /// Optional URL authorization hook checked during prepare and execute.
  std::function<AgentResult<void>(std::string_view url)> authorize_url;
  /// Optional localized preview title for web_search approvals.
  std::function<std::string()> search_title;
  /// Optional localized preview title for web_fetch approvals.
  std::function<std::string()> fetch_title;
  /// Optional custom approval summary formatter for web_search.
  std::function<std::string(const WebSearchRequest&)> format_search_preview;
  /// Optional custom approval summary formatter for web_fetch.
  std::function<std::string(const WebFetchRequest&)> format_fetch_preview;
  /// Optional host permission revision capture checked before and after execution.
  std::function<std::string()> capture_revision;
  /// Optional predicate returning true when a previously captured revision is no longer current.
  std::function<bool(std::string_view revision)> revision_changed;
  /// Default extraction format for web_fetch calls.
  WebFetchFormat default_fetch_format = WebFetchFormat::Markdown;
  /// When true, emits a WebSourcesContent custom block alongside model_value for UI citation cards.
  bool emit_source_blocks = true;
};

/// @brief Builds a ToolDefinition for web_search (ToolEffect::Read, ToolConcurrency::ReadOnly).
ToolDefinition MakeWebSearchTool(WebToolsOptions options);

/// @brief Builds a ToolDefinition for web_fetch (ToolEffect::Read, ToolConcurrency::ReadOnly).
ToolDefinition MakeWebFetchTool(WebToolsOptions options);

} // namespace huxerui::agentkit
