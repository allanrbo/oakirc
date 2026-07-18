#include "saslclient.h"

#include <iostream>
#include <string>

namespace {
bool Check(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << message << '\n';
        return false;
    }
    return true;
}

bool TestRfc7677Exchange() {
    //
    // Arrange
    //
    ScramSha256Client client;
    auto first = client.Start("user", "rOprNGfwEbeRWgbNEkqO");
    std::string final;
    std::string error;

    //
    // Act
    //
    auto continued = client.Continue(
            "r=rOprNGfwEbeRWgbNEkqO%hvYDpWUa2RaTCAfuxFIlj)hNlF$k0,"
            "s=W22ZaJ0SNY7soEsUEjb6gQ==,i=4096",
            "pencil",
            6,
            final,
            error);
    auto finished = client.Finish("v=6rriTRBi23WpRR/wtup+mMhUZUn/dB5nLTJRsjl95G4=", error);

    //
    // Assert
    //
    return Check(first == "n,,n=user,r=rOprNGfwEbeRWgbNEkqO", "client-first message was incorrect") &&
           Check(continued, "RFC SCRAM challenge failed: " + error) &&
           Check(
                   final == "c=biws,r=rOprNGfwEbeRWgbNEkqO%hvYDpWUa2RaTCAfuxFIlj)hNlF$k0,"
                           "p=dHzbZapWIk4jUhN+Ute9ytag9zjfMHgsqmmiz7AndVQ=",
                   "client proof did not match RFC 7677") &&
           Check(finished, "RFC server signature was rejected: " + error);
}

bool TestInvalidServerIdentity() {
    //
    // Arrange
    //
    ScramSha256Client client;
    client.Start("user", "rOprNGfwEbeRWgbNEkqO");
    std::string final;
    std::string error;
    client.Continue(
            "r=rOprNGfwEbeRWgbNEkqOserver,s=W22ZaJ0SNY7soEsUEjb6gQ==,i=4096",
            "pencil",
            6,
            final,
            error);

    //
    // Act
    //
    auto finished = client.Finish("v=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=", error);

    //
    // Assert
    //
    return Check(!finished, "invalid SCRAM server signature was accepted") &&
           Check(error.find("could not be verified") != std::string::npos,
                   "invalid server identity did not produce a useful error");
}
}  // namespace

int main() {
    if (!TestRfc7677Exchange() || !TestInvalidServerIdentity()) {
        return 1;
    }
    return 0;
}
