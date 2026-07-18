#include "ircmessage.h"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 64 * 1024) {
        return 0;
    }

    // Exercise parsing, redaction, line extraction, and plain-text rendering together.
    std::string input(reinterpret_cast<const char *>(data), size);
    auto message = IrcMessage::Parse(input);
    RedactIrcLine(input);
    ExtractIrcLines(input);
    if (!message.params.empty()) {
        BufferMessage displayed;
        displayed.sender = message.Nick();
        displayed.text = message.params.back();
        displayed.type = MessageType::Chat;
        FormatBufferMessage(displayed);
    }
    return 0;
}
