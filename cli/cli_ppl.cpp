// Perplexity mode: score a fixed text instead of generating one. It opens the same session with the
// same flags, so a lossy setting is priced under exactly the configuration it ships with, and every
// cell scores the same tokens, which is the whole point.
#include "cli.h"

#include "bmoe/session.h"

#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace bmoe::cli {

int run_ppl(const CliOptions & o, const RunSinks & sinks) {
    std::vector<std::string> paths;
    if (!o.ppl_path.empty()) paths.push_back(o.ppl_path);
    if (!o.ppl_list.empty()) {
        std::ifstream lf(o.ppl_list);
        if (!lf) {
            std::fprintf(stderr, "bmoe: cannot open --ppl-list file '%s'\n", o.ppl_list.c_str());
            return 2;
        }
        std::string line;
        while (std::getline(lf, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                line.pop_back();
            if (!line.empty() && line[0] != '#') paths.push_back(line);
        }
    }
    std::string error;
    const SessionConfig sc = session_config_from(o.cfg);
    std::unique_ptr<Session> session = Session::open(sc, error, sinks.route_trace, sinks.compute_trace, sinks.io_trace);
    if (!session) {
        std::fprintf(stderr, "bmoe: %s\n", flags_named(error).c_str());
        return 1;
    }
    for (const std::string & path : paths) {
        std::ifstream tf(path, std::ios::binary);
        if (!tf) {
            std::fprintf(stderr, "bmoe: cannot open --ppl file '%s'\n", path.c_str());
            return 2;
        }
        std::ostringstream ts;
        ts << tf.rdbuf();
        PplRequest pr;
        pr.text = ts.str();
        pr.skip = o.ppl_skip;
        pr.step = o.ppl_step;
        pr.choices = o.ppl_choices;
        const PplResult pres = session->perplexity(pr);
        if (!pres.ok) {
            std::fprintf(stderr, "bmoe: perplexity failed on '%s': %s\n", path.c_str(),
                         flags_named(pres.error).c_str());
            return 1;
        }
        if (paths.size() > 1) std::printf("ppl-file: %s\n", path.c_str());
        std::printf("ppl: %.4f  nll: %.5f  next-token hits: %d/%d (%.1f%%)  %.2f s\n", pres.ppl, pres.nll, pres.n_top1,
                    pres.n_scored, pres.n_scored > 0 ? 100.0 * pres.n_top1 / pres.n_scored : 0.0, pres.seconds);
        if (!pres.choice_logp.empty()) {
            std::printf("ppl-choices:");
            for (size_t k = 0; k < pres.choice_logp.size(); ++k)
                std::printf(" %s=%.4f", o.ppl_choices[k].c_str(), pres.choice_logp[k]);
            std::printf("\n");
        }
        // Say what the policy did, always. A lossy flag that touched nothing scored the
        // baseline, and a table of identical perplexities is the least obvious way to be told so.
        std::printf("ppl-policy: %lld/%lld routed experts dropped, %lld/%lld reranked slots substituted\n",
                    pres.experts_dropped, pres.experts_routed, pres.experts_substituted, pres.experts_reranked);
        std::fflush(stdout);
    }
    return 0;
}

} // namespace bmoe::cli
