#include "sinks/effective_sink.h"
#include "compress/zstd_compress.h"
#include "crypt/aes_crypt.h"
#include "msg_protobuf/effective_msg.pb.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <streambuf>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace Logger {
struct EffectiveSinkTestAccess {
    static std::ostream& Output(EffectiveSink& sink) { return sink.ofs_; }

    static bool MasterAdvanced(EffectiveSink& sink) {
        std::unique_lock<std::mutex> lock(sink.mutex_, std::try_to_lock);
        return lock && !sink.is_slave_free_ && !sink.master_cache_->Empty();
    }
};
}

using namespace Logger;

// Pause inside the real flush, not in the pre-write hook outside the old lock.
class WriteProbe : public std::streambuf {
public:
    WriteProbe(std::ostream& out, int delay_ms, bool pause)
        : out_(out), original_(out.rdbuf(this)), delay_ms_(delay_ms), pause_(pause) {}
    ~WriteProbe() override { out_.rdbuf(original_); }

    std::promise<void> entered;
    std::promise<void> resume;
    Clock::duration waited{};

private:
    std::streamsize xsputn(const char* data, std::streamsize n) override {
        return original_->sputn(data, n);
    }
    int sync() override {
        if (pause_) {
            pause_ = false;
            entered.set_value();
            if (resume.get_future().wait_for(5s) != std::future_status::ready) return -1;
        }
        if (delay_ms_) {
            const auto start = Clock::now();
            std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms_));
            waited += Clock::now() - start;
        }
        return original_->pubsync();
    }
    std::ostream& out_;
    std::streambuf* original_;
    int delay_ms_;
    bool pause_;
};

static std::string BusinessMessage(size_t i, size_t length, std::mt19937& rng) {
    const char* paths[] = {"order", "stock", "items", "users"};
    const auto user = rng() % 1000000;
    const auto path = paths[rng() % 4];
    const auto status = rng() % 20 ? 200 : 503;
    const auto ms = rng() % 2000;
    auto msg = fmt::format("INFO req={:08} user={:06} GET /api/v1/{} code={} ms={:04}",
                           10000000 + i, user, path, status, ms);
    if (length >= 120) {
        const auto trace = (uint64_t(rng()) << 32);
        msg += fmt::format(" trace={:016x} region=cn-east-1 client=android1", trace | rng());
    }
    if (length >= 190) {
        const auto a = rng() % 256, b = rng() % 256, c = rng() % 256;
        const auto bytes = rng() % 1000000;
        msg += fmt::format(" service=order-api ip=10.{:03}.{:03}.{:03} bytes={:09} cache={} retry={}",
                           a, b, c, bytes, rng() % 2 ? "hit" : "off", status == 200 ? 0 : 1);
    }
    if (length > 190) {
        msg += " spans=";
        while (msg.size() < length) msg += fmt::format("{:08x},", rng());
        msg.resize(length);
    }
    if (msg.size() != length) throw std::runtime_error("invalid business message length");
    return msg;
}

struct Sizes {
    size_t raw = 0, compressed = 0, file = 0;
};

static size_t Verify(const fs::path& path, std::string& priv,
                     const std::vector<std::string>& messages, Sizes& sizes) {
    sizes.file += fs::file_size(path);
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("missing output");
    size_t index = 0, chunks = 0;
    while (in.peek() != EOF) {
        Detail::ChunkHead chunk;
        if (!in.read(reinterpret_cast<char*>(&chunk), sizeof(chunk)) ||
            chunk.magic != Detail::ChunkHead::kMagic || !chunk.size || chunk.size > 65536)
            throw std::runtime_error("invalid chunk");
        ++chunks;
        std::string hex(chunk.pub_key, 130);
        auto pub = Crypt::HexToBinary(hex);
        Crypt::AESCrypt aes(Crypt::GenECDHAgreeKey(priv, pub));
        Compress::ZstdCompression zstd;
        size_t remaining = chunk.size;
        while (remaining) {
            Detail::ItemHead item;
            if (remaining < sizeof(item) || !in.read(reinterpret_cast<char*>(&item), sizeof(item)) ||
                item.magic != Detail::ItemHead::kMagic || !item.size || item.size > remaining - sizeof(item))
                throw std::runtime_error("invalid record");
            std::string bytes(item.size, 0);
            if (!in.read(bytes.data(), item.size)) throw std::runtime_error("short record");
            auto compressed = aes.Decrypt(bytes.data(), bytes.size());
            auto raw = zstd.DeCompress(compressed.data(), compressed.size());
            sizes.raw += raw.size();
            sizes.compressed += compressed.size();
            EffectiveMsg msg;
            if (!msg.ParseFromString(raw) || index >= messages.size() || msg.log_info() != messages[index++])
                throw std::runtime_error("message mismatch");
            remaining -= sizeof(item) + item.size;
        }
    }
    if (index != messages.size()) throw std::runtime_error("lost messages");
    return chunks;
}

int main(int argc, char** argv) {
    const bool probe = argc == 1;
    const bool measure = argc == 3;
    const bool business = measure && std::string(argv[1]) == "business";
    if (measure && !business && std::string(argv[1]) != "random") return 2;
    const size_t length = measure ? std::stoul(argv[2]) : 512;
    if (length < 8 || length > 1024) return 2;
    const int delay_ms = probe || measure ? 0 : std::stoi(argv[1]);
    const size_t count = probe ? 2 : 30000;
    std::mt19937 random(42);
    std::vector<std::string> messages(count, std::string(length, ' '));
    for (size_t i = 0; i < count; ++i) {
        if (business) {
            messages[i] = BusinessMessage(i, length, random);
            continue;
        }
        for (char& c : messages[i]) c = char(32 + random() % 95);
        messages[i].replace(0, 8, std::to_string(10000000 + i));
    }

    const auto parent = fs::current_path();
    const auto dir = parent / ("parallel-" + std::to_string(Clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) return 2;
    fs::current_path(dir); // Isolate the two fixed mmap filenames.
    auto [priv, pub] = Crypt::GenECDHKey();
    EffectiveSink::Conf conf;
    conf.dir = dir;
    conf.file_name = "parallel";
    conf.other_public_key = Crypt::BinaryToHex(pub);
    conf.passed_time_interval = 60min;
    conf.worker_threads = 1;
    conf.max_pending_bytes = 64 << 20;
    conf.critical_reserve_bytes = 1 << 20;
    conf.max_record_bytes = 4096;
    conf.cache_payload_limit = 65536;
    conf.cache_flush_ratio = probe ? 1.0 / 65536 : 0.8;
    conf.single_size = megabytes(64);
    bool overlap = false;
    long long us, submit_us, wait_us;
    std::vector<long long> latency(count);
    Sizes sizes;
    size_t chunks = 0;
    {
        EffectiveSink sink(conf);
        std::unique_ptr<WriteProbe> io;
        std::future<void> entered;
        if (!measure) {
            io = std::make_unique<WriteProbe>(EffectiveSinkTestAccess::Output(sink), delay_ms, probe);
            entered = io->entered.get_future();
        }
        const auto start = Clock::now();
        for (size_t i = 0; i < count; ++i) {
            LogMsg msg(SourceLocation("parallel.cpp", 42, "bench"), LogLevel::kInfo, messages[i]);
            const auto call = measure ? Clock::now() : Clock::time_point{};
            sink.Log(msg);
            if (measure) latency[i] = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - call).count();
            if (probe && i == 0 && entered.wait_for(3s) != std::future_status::ready)
                throw std::runtime_error("writer did not start");
        }
        submit_us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
        if (probe) {
            const auto deadline = Clock::now() + 1s;
            while (!(overlap = EffectiveSinkTestAccess::MasterAdvanced(sink)) && Clock::now() < deadline)
                std::this_thread::sleep_for(1ms);
            io->resume.set_value();
        }
        sink.Flush();
        us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
        wait_us = io ? std::chrono::duration_cast<std::chrono::microseconds>(io->waited).count() : 0;
        if (!EffectiveSinkTestAccess::Output(sink)) throw std::runtime_error("output error");
        // Check the file before Stop() can perform another flush.
        for (auto& file : fs::directory_iterator(dir)) {
            if (file.path().extension() == ".log") chunks += Verify(file.path(), priv, messages, sizes);
        }
        sink.Stop();
    }
    if (!chunks) throw std::runtime_error("no log");
    fs::current_path(parent);
    fs::remove_all(dir);
    std::cout << "verified=" << count << " chunks=" << chunks << " delay_ms=" << delay_ms
              << " wait_us=" << wait_us << " us=" << us << " logs_s=" << count * 1000000.0 / us;
    if (probe) std::cout << " overlap=" << overlap;
    if (measure) {
        std::sort(latency.begin(), latency.end());
        std::cout << " submit_us=" << submit_us << " p50_ns=" << latency[count / 2 - 1]
                  << " p95_ns=" << latency[count * 95 / 100 - 1] << " p99_ns=" << latency[count * 99 / 100 - 1]
                  << " raw=" << sizes.raw << " compressed=" << sizes.compressed << " file=" << sizes.file;
    }
    std::cout << std::endl;
    return probe && !overlap ? 1 : 0;
}
