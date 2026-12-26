#include <cstdint>
#include <cstdio>
#include <cstring>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>

#include "context/thread_pool.h"

// This deliberately failing example is not part of the normal test suite.
// It uses the project's real executor thread pool, but does not change Log().
namespace {
constexpr std::size_t kPayloadBytes = 64;

#if defined(_MSC_VER)
#define DEMO_NOINLINE __declspec(noinline)
#else
#define DEMO_NOINLINE __attribute__((noinline))
#endif

DEMO_NOINLINE unsigned ConsumeLogPayload(const char* payload) {
    // Volatile reads keep the demonstration access observable to the compiler.
    const volatile unsigned char* bytes =
        reinterpret_cast<const volatile unsigned char*>(payload);
    unsigned checksum = 0;
    for (std::size_t i = 0; i < kPayloadBytes; ++i) {
        checksum += bytes[i];  // ASan reports the invalid read here in --bug.
    }
    return checksum;
}

unsigned RunBug(MthreadPool& pool) {
    std::promise<void> release;
    auto ready = release.get_future().share();
    auto producer = std::make_unique<char[]>(kPayloadBytes);
    std::memset(producer.get(), 'L', kPayloadBytes);
    const char* borrowed = producer.get();

    auto result = pool.Submit([ready, borrowed]() {
        ready.wait();
        return ConsumeLogPayload(borrowed);
    });
    if (!result) {
        throw std::runtime_error("demo task was rejected");
    }

    // The worker cannot read until after this buffer has been freed.
    producer.reset();
    std::fprintf(stderr, "BUG: producer freed payload before worker read\n");
    release.set_value();
    return result->get();
}

unsigned RunFixed(MthreadPool& pool) {
    std::promise<void> release;
    auto ready = release.get_future().share();
    std::shared_ptr<char[]> producer(new char[kPayloadBytes],
                                     std::default_delete<char[]>());
    std::memset(producer.get(), 'L', kPayloadBytes);

    // The task owns a reference; releasing the producer does not free the data.
    auto result = pool.Submit([ready, owner = producer]() {
        ready.wait();
        return ConsumeLogPayload(owner.get());
    });
    if (!result) {
        throw std::runtime_error("demo task was rejected");
    }
    producer.reset();
    release.set_value();
    return result->get();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2 || (std::string(argv[1]) != "--bug" &&
                      std::string(argv[1]) != "--fixed")) {
        std::fprintf(stderr, "Usage: %s --bug|--fixed\n", argv[0]);
        return 2;
    }
    try {
        MthreadPool pool(1);
        if (!pool.Start()) {
            throw std::runtime_error("could not start task worker");
        }
        const bool bug = std::string(argv[1]) == "--bug";
        const unsigned checksum = bug ? RunBug(pool) : RunFixed(pool);
        pool.Stop();
        if (bug) {
            std::fprintf(stderr, "UNEXPECTED: unsafe read returned %u\n", checksum);
            return 3;
        }
        if (checksum != kPayloadBytes * static_cast<unsigned>('L')) {
            throw std::runtime_error("payload checksum mismatch");
        }
        std::printf("FIXED PASS: payload checksum=%u\n", checksum);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "DEMO ERROR: %s\n", error.what());
        return 2;
    }
}
