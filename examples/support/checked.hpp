#ifndef IMTG_EXAMPLES_CHECKED_HPP
#define IMTG_EXAMPLES_CHECKED_HPP

#include <imtg/core.hpp>

#include <stdexcept>
#include <utility>

namespace example {

// Throw only inside these example hosts. A failed operation unwinds the
// current UnitOfWork; do not print transport details, payloads or credentials.
inline void require(bool valid)
{
    if (!valid) throw std::runtime_error("unconfirmed operation");
}

template<class T>
T checked(imtg::Result<T> result)
{
    require(result.has_value());
    return std::move(result).value();
}

inline void checked(imtg::Result<void> result)
{
    require(result.has_value());
}

} // namespace example

#endif
