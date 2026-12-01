#include <cstdio>
#include <string>
#include <sys/neutrino.h>
#include <sys/trace.h>
#include <signal.h>
#include <thread>
#include <unistd.h>

int main(int argc, char **argv) {
    // Bound the entire probe, including a blocked send, receive or join.
    alarm(5);
    const bool crash = argc > 1 && std::string(argv[1]) == "crash";
    const unsigned marker_magic = 0x49524953u;
    const unsigned marker_transaction = 1u;
    auto mark = [&](int event) {
        if (crash) trace_logi(event, marker_magic, marker_transaction);
    };
    int channel = ChannelCreate(_NTO_CHF_PRIVATE);
    if (channel == -1) {
        std::perror("ChannelCreate");
        return 1;
    }
    int connection = ConnectAttach(0, getpid(), channel, _NTO_SIDE_CHANNEL, 0);
    if (connection == -1) {
        std::perror("ConnectAttach");
        ChannelDestroy(channel);
        return 1;
    }
    bool replied = false;
    std::thread server([&] {
        int request = 0;
        rcvid_t id = MsgReceive(channel, &request, sizeof(request), nullptr);
        if (id > 0 && request == 41) {
            int response = request + 1;
            mark(701);
            replied = MsgReply(id, 0, &response, sizeof(response)) == 0;
            if (replied) mark(702);
        }
    });
    mark(700);
    int request = 41;
    int response = 0;
    int status = MsgSend(connection, &request, sizeof(request), &response, sizeof(response));
    server.join();
    ConnectDetach(connection);
    ChannelDestroy(channel);
    alarm(0);
    if (status == 0 && replied && response == 42) {
        std::puts("QNX IPC: send/receive/reply OK");
        std::fflush(stdout);
        if (crash) kill(getpid(), SIGKILL);
        return 0;
    }
    std::fputs("QNX IPC round trip failed\n", stderr);
    return 1;
}
