// Which model of a family (one repository's variants: the same weights at several sizes) is the one to
// offer on this machine, decided from what the check says of each (model_inspect.h) and nothing else:
// no quantization, architecture, vendor or device is named here. The rule is one sentence: the largest
// variant that is good here; where none is, the fastest that runs; where nothing is priced (the machine
// is not measured yet), the largest that runs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "bmoe/model_profile.h"

namespace bmoe::server {

// A reader's pace, in tokens a second: the line between a model that answers as fast as a person reads
// and one that keeps them waiting. It is a property of the reader, the same on every machine, never of a
// device or a model; a model priced at it or faster is good here, wherever here is.
constexpr double k_reading_tok_s = 8.0;

// The fewest bits a weight a list offers: below two, a quantization keeps too little of a model for its
// answers to be worth the speed, so a larger model squeezed there is not offered over a smaller one
// kept whole. A property of quantization, the same on every machine and for every model.
constexpr double k_min_bits_per_weight = 2.0;

// The bits a weight of the weights that make a model's size: a MoE's routed experts (the bytes of their
// tensors over their parameters), else the whole file over every parameter. A quantization that
// keeps the shared layers wide and squeezes the experts is judged by the experts. 0 when unknown.
double weight_bits(const ModelProfile & m);

// Whether a list offers this model here at all, and why not, in a sentence. Two rules: no fewer bits a
// weight than k_min_bits_per_weight (`bits` 0 when unknown passes), where `floor` says the same model is
// offered at that or more (a model that exists only at fewer bits was made that way, not squeezed); and
// a dense model (`dense`, no routed experts to stream) only where its whole file fits in what this
// process may hold (`budget`, 0 when unknown passes): past that, every token reads it whole from storage.
struct Offer {
    bool ok = true;
    std::string why;
};
Offer offer_here(double bits, bool floor, bool dense, uint64_t bytes, uint64_t budget);

// What the check said of one variant: its size, whether it runs here (it can be downloaded and the
// verdict is that it fits or runs whole from its file), and its speed where the machine is measured.
struct VariantCheck {
    uint64_t bytes = 0;
    bool runs = false;
    bool priced = false; // the machine was measured, so `tok_s` is the rules' price
    double tok_s = 0.0;
};

// Runs here, and is priced at a reader's pace or faster.
bool good_here(const VariantCheck & v);

// The variant the rule picks, `v` ascending by bytes; -1 when none runs here.
int pick_variant(const std::vector<VariantCheck> & v);

// The pick made on estimates (`checks`, each variant priced from one header scaled to its size), then
// confirmed on the picked variant's own header (`confirm` replaces its estimate with the real check;
// false when it could not be read). A variant whose real check moves it out of the pick is replaced by
// the rule's next answer, so a confirmation never adds a variant the estimates did not weigh, and each
// variant is confirmed at most once: the loop is bounded by the family's size. -1 when none runs, or
// `failed` true when a confirmation could not be read; `confirmed` counts the headers read.
int pick_confirmed(std::vector<VariantCheck> checks,
                   const std::function<bool(size_t, VariantCheck &)> & confirm,
                   int & confirmed,
                   bool & failed);

// The profile of another size of the same weights: every byte figure scaled by `ratio` (the size of the
// other file against this one's), the counts, shapes and parameters kept. An estimate, to weigh a
// family's variants on one header; the variant picked is confirmed on its own.
ModelProfile scaled_profile(const ModelProfile & m, double ratio);

} // namespace bmoe::server
