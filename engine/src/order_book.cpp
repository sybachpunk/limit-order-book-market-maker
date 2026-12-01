#include "lob/order_book.hpp"

namespace lob {

// Explicit instantiations: compile both ladder variants once, so a template
// error surfaces here rather than in whichever test first uses a method.
template class BasicOrderBook<ArrayLadder>;
template class BasicOrderBook<MapLadder>;

}  // namespace lob
