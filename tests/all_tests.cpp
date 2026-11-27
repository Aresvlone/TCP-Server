#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include <sys/socket.h>
#include <atomic>
#include <unistd.h>

#include "../src/protocol.h"
#include "../src/server.h"
#include "../src/socket_util.h"
#include "../src/thread_pool.h"

void testProtocolOriginal() {
    std::cout << "[Test] Protocol original tests...\n";
    {
        // HeaderSplitAcrossFeeds
        const std::string frame = encodeFrame("hello");
        FrameDecoder decoder;
        decoder.feed(frame.data(), 2);
        assert(!decoder.next().has_value());
        decoder.feed(frame.data() + 2, frame.size() - 2);
        const auto payload = decoder.next();
        assert(payload.has_value());
        assert(*payload == "hello");
    }
    {
        // PayloadSplitAcrossFeeds
        const std::string frame = encodeFrame("hello");
        FrameDecoder decoder;
        decoder.feed(frame.data(), kFrameHeaderSize + 2);
        assert(!decoder.next().has_value());
        decoder.feed(frame.data() + kFrameHeaderSize + 2, 3);
        const auto payload = decoder.next();
        assert(payload.has_value());
        assert(*payload == "hello");
    }
    {
        // ReturnsSeveralFramesFromOneFeed
        const std::string frames = encodeFrame("first") + encodeFrame("second");
        FrameDecoder decoder;
        decoder.feed(frames.data(), frames.size());
        const auto first = decoder.next();
        const auto second = decoder.next();
        assert(first.has_value() && *first == "first");
        assert(second.has_value() && *second == "second");
        assert(!decoder.next().has_value());
    }
    {
        // KeepsLeftoverBytesForTheNextFeed
        const std::string first = encodeFrame("first");
        const std::string second = encodeFrame("second");
        FrameDecoder decoder;
        decoder.feed((first + second).data(), first.size() + kFrameHeaderSize + 2);
        const auto first_payload = decoder.next();
        assert(first_payload.has_value() && *first_payload == "first");
        assert(!decoder.next().has_value());

        decoder.feed(second.data() + kFrameHeaderSize + 2, 4);
        const auto second_payload = decoder.next();
        assert(second_payload.has_value() && *second_payload == "second");
    }
    {
        // RejectsZeroLength
        const char invalid_header[] = {0, 0, 0, 0};
        FrameDecoder decoder;
        decoder.feed(invalid_header, sizeof(invalid_header));
        assert(decoder.hasError());
        assert(!decoder.next().has_value());
    }
    {
        // RejectsOversizedLength
        const char invalid_header[] = {0, 1, 0, 1};
        FrameDecoder decoder;
        decoder.feed(invalid_header, sizeof(invalid_header));
        assert(decoder.hasError());
        assert(!decoder.next().has_value());
    }
    {
        // ManySmallFramesInOneFeed (Test for #3: read offset and compaction)
        constexpr int kNumFrames = 200;
        std::string combined;
        for (int i = 0; i < kNumFrames; ++i) {
            combined += encodeFrame("msg" + std::to_string(i));
        }

        FrameDecoder decoder;
        decoder.feed(combined.data(), combined.size());

        for (int i = 0; i < kNumFrames; ++i) {
            const auto payload = decoder.next();
            assert(payload.has_value());
            assert(*payload == ("msg" + std::to_string(i)));
        }
        assert(!decoder.next().has_value());
        assert(!decoder.hasError());
    }
    std::cout << "  -> Protocol original tests PASSED\n";
}

void testFdSelfReset() {
    std::cout << "[Test] Fd self-reset bug fix...\n";
    int sv[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    {
        Fd fd(sv[0]);
        int raw_fd = fd.get();
        assert(raw_fd >= 0);

        // Calling reset with the same FD must be a no-op!
        fd.reset(raw_fd);
        assert(fd.get() == raw_fd);

        // Writing to it should still work because it was NOT closed!
        char c = 'x';
        assert(::write(fd.get(), &c, 1) == 1);
        char recv_c = 0;
        assert(::read(sv[1], &recv_c, 1) == 1);
        assert(recv_c == 'x');
    }
    // Now sv[0] is closed by Fd destructor
    char c = 'y';
    assert(::write(sv[0], &c, 1) == -1); // should fail because closed
    ::close(sv[1]);
    std::cout << "  -> Fd self-reset test PASSED\n";
}

void testOversizedPayloadHandling() {
    std::cout << "[Test] Oversized payload clamping...\n";
    std::string large_payload(70000, 'A');
    std::string frame = encodeFrame(large_payload);

    // Frame size should be kFrameHeaderSize + kMaximumPayloadSize
    assert(frame.size() == kFrameHeaderSize + kMaximumPayloadSize);

    // Decoder must accept it without error
    FrameDecoder decoder;
    decoder.feed(frame.data(), frame.size());
    assert(!decoder.hasError());
    auto decoded = decoder.next();
    assert(decoded.has_value());
    assert(decoded->size() == kMaximumPayloadSize);
    std::cout << "  -> Oversized payload test PASSED\n";
}

void testNicknameRules() {
    std::cout << "[Test] Nickname uniqueness and length limits...\n";
    ClientRegistry registry;

    int sv1[2];
    int sv2[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv1) == 0);
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv2) == 0);

    auto client1 = registry.add(sv1[0]);
    auto client2 = registry.add(sv2[0]);
    assert(client1 != nullptr);
    assert(client2 != nullptr);

    // Unique default nicknames
    assert(!client1->nick().empty());
    assert(!client2->nick().empty());
    assert(client1->nick() != client2->nick());

    // Valid nickname
    assert(registry.setNick(client1->fd(), "alice"));
    assert(client1->nick() == "alice");

    // Duplicate nickname rejected
    assert(!registry.setNick(client2->fd(), "alice"));
    assert(client2->nick() != "alice");

    // Oversized nickname rejected (>32 chars)
    std::string long_nick(33, 'x');
    assert(!registry.setNick(client2->fd(), long_nick));

    // Empty nickname rejected
    assert(!registry.setNick(client2->fd(), ""));

    // Setting unique nickname succeeds
    assert(registry.setNick(client2->fd(), "bob"));
    assert(client2->nick() == "bob");

    // Client 1 changes nick
    assert(registry.setNick(client1->fd(), "charlie"));
    assert(client1->nick() == "charlie");

    // Now client 2 can claim "alice"
    assert(registry.setNick(client2->fd(), "alice"));
    assert(client2->nick() == "alice");

    // Lookup by nick
    auto found = registry.findClientByNick("alice");
    assert(found == client2);
    assert(registry.findClientByNick("nonexistent") == nullptr);

    registry.remove(client1);
    registry.remove(client2);
    ::close(sv1[1]);
    ::close(sv2[1]);
    std::cout << "  -> Nickname rules test PASSED\n";
}

void testConnectionLimit() {
    std::cout << "[Test] Connection limit...\n";
    ClientRegistry registry(2); // limit to 2

    int sv1[2], sv2[2], sv3[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv1) == 0);
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv2) == 0);
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv3) == 0);

    auto c1 = registry.add(sv1[0]);
    assert(c1 != nullptr);
    auto c2 = registry.add(sv2[0]);
    assert(c2 != nullptr);

    // Exceeds limit
    auto c3 = registry.add(sv3[0]);
    assert(c3 == nullptr);

    // Remove one
    registry.remove(c1);
    assert(registry.clientCount() == 1);

    // Now adding c3 succeeds
    c3 = registry.add(sv3[0]);
    assert(c3 != nullptr);
    assert(registry.clientCount() == 2);

    registry.remove(c2);
    registry.remove(c3);
    ::close(sv1[1]);
    ::close(sv2[1]);
    ::close(sv3[1]);
    ::close(sv1[0]); // sv1[0] was removed so close it
    std::cout << "  -> Connection limit test PASSED\n";
}

void testBroadcastSerializationAndCleanup() {
    std::cout << "[Test] Broadcast serialization and failed send cleanup...\n";
    ClientRegistry registry;

    int sv1[2], sv2[2], sv3[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv1) == 0);
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv2) == 0);
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv3) == 0);

    auto c1 = registry.add(sv1[0]);
    auto c2 = registry.add(sv2[0]);
    auto c3 = registry.add(sv3[0]);
    registry.setNick(c1->fd(), "client1");
    registry.setNick(c2->fd(), "client2");
    registry.setNick(c3->fd(), "client3");

    // Close c2 peer socket so sending to c2 will fail
    ::close(sv2[1]);

    // Send broadcast from c1
    auto recipients = registry.snapshotExcept(c1->fd());
    assert(recipients.size() == 2);

    const std::string frame = encodeFrame("client1: hello all");
    for (const auto& recipient : recipients) {
        if (!recipient->sendFrame(frame)) {
            registry.remove(recipient);
        }
    }

    // c2 should have failed send and been removed from registry!
    assert(registry.findClientByNick("client2") == nullptr);
    assert(registry.findClientByNick("client3") != nullptr);

    // sv3[1] should receive the frame cleanly
    char buf[1024];
    ssize_t n = ::read(sv3[1], buf, sizeof(buf));
    assert(n > 0);
    FrameDecoder decoder;
    decoder.feed(buf, n);
    auto msg = decoder.next();
    assert(msg.has_value());
    assert(*msg == "client1: hello all");

    registry.remove(c1);
    registry.remove(c3);
    ::close(sv1[1]);
    ::close(sv3[1]);
    std::cout << "  -> Broadcast serialization and cleanup test PASSED\n";
}

void testEndToEndClientHandler() {
    std::cout << "[Test] End-to-end client handler with commands...\n";
    ClientRegistry registry;

    int sv1[2], sv2[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv1) == 0);
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv2) == 0);

    std::thread t1(handleClient, sv1[0], std::ref(registry));
    std::thread t2(handleClient, sv2[0], std::ref(registry));

    // Send /nick alice from client 1
    std::string nick_cmd = encodeFrame("/nick alice");
    assert(::send(sv1[1], nick_cmd.data(), nick_cmd.size(), 0) == (ssize_t)nick_cmd.size());

    // Send /nick bob from client 2
    std::string nick_cmd2 = encodeFrame("/nick bob");
    assert(::send(sv2[1], nick_cmd2.data(), nick_cmd2.size(), 0) == (ssize_t)nick_cmd2.size());

    // Give a short moment for threads to process
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    assert(registry.findClientByNick("alice") != nullptr);
    assert(registry.findClientByNick("bob") != nullptr);

    char buf[1024];
    ssize_t n = 0;

    // A duplicate nickname is rejected only for the requester.
    std::string duplicate_nick = encodeFrame("/nick alice");
    assert(::send(sv2[1], duplicate_nick.data(), duplicate_nick.size(), 0) ==
           (ssize_t)duplicate_nick.size());
    n = ::recv(sv2[1], buf, sizeof(buf), 0);
    assert(n > 0);
    FrameDecoder duplicate_decoder;
    duplicate_decoder.feed(buf, n);
    auto duplicate_reply = duplicate_decoder.next();
    assert(duplicate_reply.has_value() && *duplicate_reply == "error: nick taken");

    // Re-sending the client's own nickname remains valid.
    std::string own_nick = encodeFrame("/nick bob");
    assert(::send(sv2[1], own_nick.data(), own_nick.size(), 0) == (ssize_t)own_nick.size());
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    assert(registry.findClientByNick("bob") != nullptr);

    // Send /ping from client 1
    std::string ping_cmd = encodeFrame("/ping");
    assert(::send(sv1[1], ping_cmd.data(), ping_cmd.size(), 0) == (ssize_t)ping_cmd.size());

    // Client 1 should receive "pong"
    n = ::recv(sv1[1], buf, sizeof(buf), 0);
    assert(n > 0);
    FrameDecoder dec1;
    dec1.feed(buf, n);
    auto pong = dec1.next();
    assert(pong.has_value() && *pong == "pong");

    // Client 1 sends private message to bob: /msg bob Hello Bob!
    std::string msg_cmd = encodeFrame("/msg bob Hello Bob!");
    assert(::send(sv1[1], msg_cmd.data(), msg_cmd.size(), 0) == (ssize_t)msg_cmd.size());

    // Client 2 should receive "alice: Hello Bob!"
    n = ::recv(sv2[1], buf, sizeof(buf), 0);
    assert(n > 0);
    FrameDecoder dec2;
    dec2.feed(buf, n);
    auto priv_msg = dec2.next();
    assert(priv_msg.has_value() && *priv_msg == "alice: Hello Bob!");

    // An unknown private-message recipient gets an error only on the sender.
    std::string unknown_msg = encodeFrame("/msg nobody secret");
    assert(::send(sv1[1], unknown_msg.data(), unknown_msg.size(), 0) ==
           (ssize_t)unknown_msg.size());
    n = ::recv(sv1[1], buf, sizeof(buf), 0);
    assert(n > 0);
    FrameDecoder unknown_decoder;
    unknown_decoder.feed(buf, n);
    auto unknown_reply = unknown_decoder.next();
    assert(unknown_reply.has_value() && *unknown_reply == "error: no such user: nobody");

    // Client 1 sends /quit
    std::string quit_cmd = encodeFrame("/quit");
    assert(::send(sv1[1], quit_cmd.data(), quit_cmd.size(), 0) == (ssize_t)quit_cmd.size());

    t1.join();
    assert(registry.findClientByNick("alice") == nullptr);

    // Client 2 closes socket
    ::close(sv2[1]);
    t2.join();
    assert(registry.findClientByNick("bob") == nullptr);
    ::close(sv1[1]);
    std::cout << "  -> End-to-end client handler test PASSED\n";
}

void testModeV2ClientHandler() {
    std::cout << "[Test] Mode v2 client handler via ThreadPool...\n";
    ClientRegistry registry;
    ThreadPool pool(4);

    int sv[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    // Simulate v2 submit and worker execution
    pool.submit([fd = sv[0], &registry]() {
        handleClient(fd, registry);
    });

    // Send /ping from client side
    std::string ping_cmd = encodeFrame("/ping");
    assert(::send(sv[1], ping_cmd.data(), ping_cmd.size(), 0) == (ssize_t)ping_cmd.size());

    // Expect pong
    char buf[1024];
    ssize_t n = ::recv(sv[1], buf, sizeof(buf), 0);
    assert(n > 0);
    FrameDecoder decoder;
    decoder.feed(buf, n);
    auto pong = decoder.next();
    assert(pong.has_value() && *pong == "pong");

    // Send /quit
    std::string quit_cmd = encodeFrame("/quit");
    assert(::send(sv[1], quit_cmd.data(), quit_cmd.size(), 0) == (ssize_t)quit_cmd.size());

    ::close(sv[1]);
    std::cout << "  -> Mode v2 client handler test PASSED\n";
}

void testThreadPool() {
    std::cout << "[Test] ThreadPool tests...\n";
    // Test 1: 1000 jobs incrementing counter
    {
        std::atomic<int> counter{0};
        {
            ThreadPool pool(4);
            for (int i = 0; i < 1000; ++i) {
                pool.submit([&counter]() {
                    counter.fetch_add(1, std::memory_order_relaxed);
                });
            }
            while (counter.load() < 1000) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        assert(counter.load() == 1000);
    }

    // Test 2: Concurrent submissions from multiple threads
    {
        std::atomic<int> counter{0};
        constexpr int kProducers = 10;
        constexpr int kJobsPer = 100;
        {
            ThreadPool pool(4);
            std::vector<std::thread> producers;
            producers.reserve(kProducers);
            for (int p = 0; p < kProducers; ++p) {
                producers.emplace_back([&pool, &counter]() {
                    for (int j = 0; j < kJobsPer; ++j) {
                        pool.submit([&counter]() {
                            counter.fetch_add(1, std::memory_order_relaxed);
                        });
                    }
                });
            }
            for (auto& producer : producers) {
                producer.join();
            }
            while (counter.load() < kProducers * kJobsPer) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        assert(counter.load() == kProducers * kJobsPer);
    }

    // Test 3: Destructor joins cleanly with no hang
    {
        const auto start = std::chrono::steady_clock::now();
        {
            ThreadPool pool(8);
            for (int i = 0; i < 20; ++i) {
                pool.submit([]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                });
            }
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        assert(elapsed < std::chrono::seconds(2));
    }

    std::cout << "  -> ThreadPool tests PASSED\n";
}

int main() {
    std::cout << "Running test suite...\n";
    testProtocolOriginal();
    testFdSelfReset();
    testOversizedPayloadHandling();
    testNicknameRules();
    testConnectionLimit();
    testBroadcastSerializationAndCleanup();
    testEndToEndClientHandler();
    testModeV2ClientHandler();
    testThreadPool();
    std::cout << "All tests passed successfully!\n";
    return 0;
}
