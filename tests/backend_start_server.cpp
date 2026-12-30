// The real server with a short probe bound for the deliberately hung module.
#include "server.h"
#include "server_seams.h"

int main(int argc, char ** argv) {
    bmoe::server::ServerSeams seams;
    seams.backend_probe_seconds = 2;
    bmoe::server::Embedding embedding;
    embedding.seams = &seams;
    return bmoe::server::run(argc, argv, embedding);
}
