#ifndef SPOT_MATCHER_INTERNAL_H
#define SPOT_MATCHER_INTERNAL_H

#include "spot/search/matcher.h"

/* Indexes already know candidate lengths; avoid decoding them for every query. */
spot_status spot_matcher_match_counted(spot_str query, spot_str candidate, size_t query_cp, size_t candidate_cp,
                                       spot_match* out);

/* Both inputs must be lowercase ASCII; same matching/quality contract. */
spot_match spot_matcher_match_ascii_folded(spot_str query, spot_str candidate);

#endif
