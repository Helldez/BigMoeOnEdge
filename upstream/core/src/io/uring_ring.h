#pragma once
// The ring operations UringReader uses, behind one small interface so a test can
// replace the kernel ring with a deterministic fake (io_lanes_test.cpp).
// Not a public interface: core/src/io only, no liburing type escapes it.
#include "platform_io.h"

#include <cstddef>
#include <cstdint>

namespace bmoe {

class Ring {
public:
    virtual ~Ring() = default;
    virtual bool ready() const = 0; // the ring exists and the kernel accepted it
    // An SQE is available without consuming it.
    virtual bool has_sqe() = 0;
    // The next two consume one SQE each; the caller must have checked has_sqe().
    virtual void prep_read(pio::fd_t fd, void * buf, size_t len, uint64_t off, uint64_t id) = 0;
    virtual void prep_cancel(uint64_t target, uint64_t tag) = 0;
    // Submits everything prepared: the count submitted, or a negative errno
    // (-EINTR included: the caller retries).
    virtual int submit() = 0;
    // Blocks for one completion: 0 fills id/res, negative is an errno.
    virtual int wait(uint64_t & id, int & res) = 0;
    // Non-blocking look at the next completion, WITHOUT consuming it: 0 fills id/res and leaves
    // the CQE in place (seen() consumes it), -EAGAIN means nothing is ready, another negative
    // errno is a ring error. A ring with no completion queue answers -ENOSYS.
    virtual int peek(uint64_t & /*id*/, int & /*res*/) { return -ENOSYS; }
    virtual void seen() = 0; // the completion returned by wait or peek is consumed, exactly once
    // The mapped virtual bytes this ring holds, for the quarantine budget's mapping check.
    // 0 for a fake that does not model a mapping.
    virtual size_t mapping_bytes() const { return 0; }
};

} // namespace bmoe
