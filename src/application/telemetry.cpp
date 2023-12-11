#include "application/telemetry.hpp"

#include <opentelemetry/context/context.h>
#include <opentelemetry/exporters/otlp/otlp_http_exporter_factory.h>
#include <opentelemetry/exporters/otlp/otlp_http_metric_exporter_factory.h>
#include <opentelemetry/sdk/metrics/export/periodic_exporting_metric_reader_factory.h>
#include <opentelemetry/sdk/metrics/meter_provider_factory.h>
#include <opentelemetry/sdk/metrics/view/view_registry_factory.h>
#include <opentelemetry/sdk/resource/resource.h>
#include <opentelemetry/sdk/trace/batch_span_processor_factory.h>
#include <opentelemetry/sdk/trace/samplers/trace_id_ratio_factory.h>
#include <opentelemetry/sdk/trace/tracer_provider_factory.h>
#include <opentelemetry/trace/context.h>
#include <opentelemetry/trace/default_span.h>
#include <opentelemetry/trace/span_startoptions.h>

#include <array>
#include <cstdint>
#include <mutex>

namespace jazebeh {
namespace {

namespace trace_api = opentelemetry::trace;
namespace metrics_api = opentelemetry::metrics;
namespace otlp = opentelemetry::exporter::otlp;
namespace sdk_metrics = opentelemetry::sdk::metrics;
namespace sdk_trace = opentelemetry::sdk::trace;

opentelemetry::nostd::string_view otel_string(const std::string_view value) {
    return opentelemetry::nostd::string_view{value.data(), value.size()};
}

std::string signal_url(std::string endpoint, const std::string_view signal) {
    while (endpoint.ends_with('/')) {
        endpoint.pop_back();
    }
    return endpoint + "/v1/" + std::string{signal};
}

template <std::size_t Size>
std::array<std::uint8_t, Size> hex_bytes(const std::string& value) {
    std::array<std::uint8_t, Size> bytes{};
    for (std::size_t index = 0; index < Size; ++index) {
        bytes[index] =
            static_cast<std::uint8_t>(std::stoul(value.substr(index * 2, 2), nullptr, 16));
    }
    return bytes;
}

template <std::size_t Size>
std::string lower_hex(const opentelemetry::nostd::span<const std::uint8_t, Size> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string value;
    value.reserve(Size * 2);
    for (const auto byte : bytes) {
        value.push_back(digits[byte >> 4U]);
        value.push_back(digits[byte & 0x0fU]);
    }
    return value;
}

}  // namespace

struct Telemetry::Span::Impl {
    opentelemetry::nostd::shared_ptr<trace_api::Span> span;
};

Telemetry::Span::Span() = default;
Telemetry::Span::Span(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
Telemetry::Span::~Span() { end(); }
Telemetry::Span::Span(Span&&) noexcept = default;
Telemetry::Span& Telemetry::Span::operator=(Span&& other) noexcept {
    if (this != &other) {
        end();
        impl_ = std::move(other.impl_);
    }
    return *this;
}

void Telemetry::Span::end() {
    if (impl_ && impl_->span) {
        impl_->span->End();
        impl_->span = nullptr;
    }
}

bool Telemetry::Span::recording() const noexcept {
    return impl_ && impl_->span && impl_->span->IsRecording();
}

struct Telemetry::Impl {
    std::string role;
    std::unique_ptr<sdk_trace::TracerProvider> tracer_provider;
    std::unique_ptr<sdk_metrics::MeterProvider> meter_provider;
    opentelemetry::nostd::shared_ptr<trace_api::Tracer> tracer;
    opentelemetry::nostd::shared_ptr<metrics_api::Meter> meter;
    opentelemetry::nostd::unique_ptr<metrics_api::Counter<std::uint64_t>> requests;
    opentelemetry::nostd::unique_ptr<metrics_api::Counter<std::uint64_t>> request_errors;
    opentelemetry::nostd::unique_ptr<metrics_api::Counter<std::uint64_t>> jobs;
    opentelemetry::nostd::unique_ptr<metrics_api::Counter<std::uint64_t>> dependency_checks;
    opentelemetry::nostd::unique_ptr<metrics_api::Histogram<double>> database_duration;
    opentelemetry::nostd::unique_ptr<metrics_api::Histogram<double>> request_duration;
    std::mutex metrics_mutex;
};

Telemetry::Telemetry(const Role role, std::string app_version, std::string host,
                     const config::Observability& config)
    : impl_{std::make_unique<Impl>()} {
    impl_->role = role_name(role);
    if (!config.enabled) {
        return;
    }

    const auto resource = opentelemetry::sdk::resource::Resource::Create(
        {{"service.name", "jazebeh-gateway"},
         {"service.version", std::move(app_version)},
         {"service.instance.id", host + "-" + impl_->role},
         {"host.name", std::move(host)},
         {"process.role", impl_->role}});

    otlp::OtlpHttpExporterOptions trace_options;
    trace_options.url = signal_url(config.otlp_endpoint, "traces");
    trace_options.timeout = std::chrono::milliseconds{config.export_timeout_ms};
    auto exporter = otlp::OtlpHttpExporterFactory::Create(trace_options);
    sdk_trace::BatchSpanProcessorOptions processor_options;
    auto processor =
        sdk_trace::BatchSpanProcessorFactory::Create(std::move(exporter), processor_options);
    auto sampler = sdk_trace::TraceIdRatioBasedSamplerFactory::Create(config.trace_sample_ratio);
    impl_->tracer_provider = sdk_trace::TracerProviderFactory::Create(std::move(processor),
                                                                      resource, std::move(sampler));
    impl_->tracer = impl_->tracer_provider->GetTracer("jazebeh.gateway", "0.2.0");

    otlp::OtlpHttpMetricExporterOptions metric_options;
    metric_options.url = signal_url(config.otlp_endpoint, "metrics");
    metric_options.timeout = std::chrono::milliseconds{config.export_timeout_ms};
    auto metric_exporter = otlp::OtlpHttpMetricExporterFactory::Create(metric_options);
    sdk_metrics::PeriodicExportingMetricReaderOptions reader_options;
    reader_options.export_interval_millis =
        std::chrono::milliseconds{config.export_timeout_ms + 1000};
    reader_options.export_timeout_millis = std::chrono::milliseconds{config.export_timeout_ms};
    auto reader = sdk_metrics::PeriodicExportingMetricReaderFactory::Create(
        std::move(metric_exporter), reader_options);
    impl_->meter_provider = sdk_metrics::MeterProviderFactory::Create(
        sdk_metrics::ViewRegistryFactory::Create(), resource);
    impl_->meter_provider->AddMetricReader(
        std::shared_ptr<sdk_metrics::MetricReader>{std::move(reader)});
    impl_->meter = impl_->meter_provider->GetMeter("jazebeh.gateway", "0.2.0");
    impl_->database_duration = impl_->meter->CreateDoubleHistogram(
        "jazebeh.database.duration", "Database operation duration", "ms");
    impl_->request_duration = impl_->meter->CreateDoubleHistogram(
        "jazebeh.http.duration", "API request duration", "ms");
    impl_->requests = impl_->meter->CreateUInt64Counter("jazebeh.http.requests");
    impl_->request_errors = impl_->meter->CreateUInt64Counter("jazebeh.http.errors");
    impl_->jobs = impl_->meter->CreateUInt64Counter("jazebeh.worker.jobs");
    impl_->dependency_checks = impl_->meter->CreateUInt64Counter("jazebeh.dependency.checks");
}

Telemetry::~Telemetry() { shutdown(); }
Telemetry::Telemetry(Telemetry&&) noexcept = default;
Telemetry& Telemetry::operator=(Telemetry&&) noexcept = default;

Telemetry::Span Telemetry::start_span(OperationContext& context,
                                      const std::string_view name) const {
    if (!impl_ || !impl_->tracer) {
        return Span{};
    }

    const auto trace_bytes = hex_bytes<16>(context.trace().trace_id);
    const auto span_bytes = hex_bytes<8>(context.trace().span_id);
    const trace_api::SpanContext parent_context{
        trace_api::TraceId{opentelemetry::nostd::span<const std::uint8_t, 16>{trace_bytes}},
        trace_api::SpanId{opentelemetry::nostd::span<const std::uint8_t, 8>{span_bytes}},
        trace_api::TraceFlags{static_cast<std::uint8_t>(context.trace().sampled ? 1 : 0)}, false};
    opentelemetry::nostd::shared_ptr<trace_api::Span> parent_span{
        new trace_api::DefaultSpan{parent_context}};
    opentelemetry::context::Context empty_context;
    auto parent = trace_api::SetSpan(empty_context, parent_span);
    trace_api::StartSpanOptions options;
    options.parent = parent;
    auto span = impl_->tracer->StartSpan(
        otel_string(name),
        {{"request.id", context.request_id()}, {"correlation.id", context.correlation_id()}},
        options);
    const auto span_context = span->GetContext();
    context.trace().trace_id = lower_hex<16>(span_context.trace_id().Id());
    context.trace().span_id = lower_hex<8>(span_context.span_id().Id());
    context.trace().sampled = span_context.trace_flags().IsSampled();
    auto impl = std::make_unique<Span::Impl>();
    impl->span = std::move(span);
    return Span{std::move(impl)};
}

void Telemetry::record_request(const std::string_view route, const int status_code,
                               const std::chrono::milliseconds duration) {
    if (!impl_ || !impl_->requests) {
        return;
    }
    std::lock_guard lock{impl_->metrics_mutex};
    impl_->requests->Add(std::uint64_t{1},
                         {{"http.route", otel_string(route)},
                          {"http.status_code", static_cast<std::int64_t>(status_code)},
                          {"http.duration_ms", static_cast<std::int64_t>(duration.count())}});
    impl_->request_duration->Record(
        std::chrono::duration<double, std::milli>(duration).count(),
        {{"http.route", otel_string(route)},
         {"http.status_code", static_cast<std::int64_t>(status_code)}},
        opentelemetry::context::Context{});
    if (status_code >= 500) {
        impl_->request_errors->Add(std::uint64_t{1}, {{"http.route", otel_string(route)}});
    }
}

void Telemetry::record_job(const std::string_view job_name, const bool succeeded) {
    if (!impl_ || !impl_->jobs) {
        return;
    }
    std::lock_guard lock{impl_->metrics_mutex};
    impl_->jobs->Add(std::uint64_t{1},
                     {{"job.name", otel_string(job_name)}, {"job.succeeded", succeeded}});
}

void Telemetry::record_dependency(const std::string_view dependency, const bool healthy) {
    if (!impl_ || !impl_->dependency_checks) {
        return;
    }
    std::lock_guard lock{impl_->metrics_mutex};
    impl_->dependency_checks->Add(std::uint64_t{1}, {{"dependency.name", otel_string(dependency)},
                                                     {"dependency.healthy", healthy}});
}

void Telemetry::record_database(const std::string_view operation,
                                const std::chrono::steady_clock::duration elapsed,
                                const bool succeeded) {
    if (impl_ && impl_->database_duration) {
        impl_->database_duration->Record(
            std::chrono::duration<double, std::milli>(elapsed).count(),
            {{"operation", otel_string(operation)}, {"succeeded", succeeded}},
            opentelemetry::context::Context{});
    }
}

void Telemetry::shutdown() {
    if (!impl_) {
        return;
    }
    std::lock_guard lock{impl_->metrics_mutex};
    impl_->requests.reset();
    impl_->request_errors.reset();
    impl_->jobs.reset();
    impl_->dependency_checks.reset();
    impl_->meter = nullptr;
    impl_->tracer = nullptr;
    if (impl_->meter_provider) {
        impl_->meter_provider->ForceFlush(std::chrono::milliseconds{2000});
        impl_->meter_provider.reset();
    }
    if (impl_->tracer_provider) {
        impl_->tracer_provider->ForceFlush(std::chrono::milliseconds{2000});
        impl_->tracer_provider.reset();
    }
}

}  // namespace jazebeh
