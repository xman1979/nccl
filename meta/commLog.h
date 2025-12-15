#ifndef COMMLOG_H_
#define COMMLOG_H_

#include <string>
#include <fmt/format.h>

struct CommLogData {
  uint64_t commId{0};
  uint64_t commHash{0xfaceb00c12345678};
  std::string commDesc{"undefined"};
  int rank{-1};
  int nRanks{-1};

  bool operator==(const CommLogData& other) const {
    return (
        commId == other.commId && commHash == other.commHash &&
        commDesc == other.commDesc && rank == other.rank &&
        nRanks == other.nRanks);
  }

  std::size_t hash() const noexcept;
};

#endif // COMMLOG_H_
