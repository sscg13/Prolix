#include "../engine.h"
#include "oranjformat.h"
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {
namespace fs = std::filesystem;

constexpr int gamesPerShard = 64;
constexpr auto shardInterval = std::chrono::seconds(10);
std::atomic<bool> datagenStop{false};
static_assert(std::atomic<bool>::is_always_lock_free);

void stopdatagen(int) { datagenStop.store(true, std::memory_order_relaxed); }

#ifndef _WIN32
int syncfile(int fd) {
  int result;
  do {
    result = fsync(fd);
  } while (result == -1 && errno == EINTR);
  return result;
}

void syncdirectory(const fs::path &directory) {
  int fd = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd == -1) {
    throw fs::filesystem_error("Opening datagen directory", directory,
                               {errno, std::generic_category()});
  }
  int result = syncfile(fd);
  int syncError = errno;
  close(fd);
  if (result == -1) {
    throw fs::filesystem_error("Syncing datagen directory", directory,
                               {syncError, std::generic_category()});
  }
}
#endif

void publishshard(const fs::path &output, const std::string &data) {
  auto temporary = output;
  temporary.replace_extension(".tmp");
#ifdef _WIN32
  auto *stream = _wfopen(temporary.c_str(), L"wb");
#else
  auto *stream = std::fopen(temporary.c_str(), "wb");
#endif
  if (!stream) {
    throw fs::filesystem_error("Opening datagen shard", temporary,
                               {errno, std::generic_category()});
  }
  std::unique_ptr<std::FILE, decltype(&std::fclose)> file(stream, &std::fclose);
  if (std::fwrite(data.data(), 1, data.size(), file.get()) != data.size() ||
      std::fflush(file.get()) != 0) {
    throw fs::filesystem_error("Writing datagen shard", temporary,
                               {errno, std::generic_category()});
  }

  // Publish the name only after the shard data has reached storage.
#ifdef _WIN32
  auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(file.get())));
  if (!FlushFileBuffers(handle)) {
    throw fs::filesystem_error("Syncing datagen shard", temporary,
                               {int(GetLastError()), std::system_category()});
  }
#else
  if (syncfile(fileno(file.get())) == -1) {
    throw fs::filesystem_error("Syncing datagen shard", temporary,
                               {errno, std::generic_category()});
  }
#endif
  if (std::fclose(file.release()) != 0) {
    throw fs::filesystem_error("Closing datagen shard", temporary,
                               {errno, std::generic_category()});
  }
#ifdef _WIN32
  if (!MoveFileExW(temporary.c_str(), output.c_str(), MOVEFILE_WRITE_THROUGH)) {
    throw fs::filesystem_error("Publishing datagen shard", temporary, output,
                               {int(GetLastError()), std::system_category()});
  }
#else
  fs::rename(temporary, output);
  syncdirectory(".");
#endif
}
} // namespace

std::ifstream datainput;
int Searcher::datagenautoplayplain() {
  resetauxdata();
  int seed = mt() % 360;
  Bitboards.parseFEN(get129600FEN(seed, seed));
  std::string game = "";
  std::string result = "";
  int moves[maxmoves];
  for (int i = 0; i < 16; i++) {
    int num_moves = Bitboards.generatemoves(i & 1, 0, moves);
    if (num_moves == 0) {
      return 0;
    }
    int rand_move = mt() % num_moves;
    Bitboards.makemove(moves[rand_move], 0);
    game += algebraic(moves[rand_move]);
    game += " ";
  }
  eval.init(Bitboards);
  if (Bitboards.generatemoves(0, 0, moves) == 0) {
    return 0;
  }
  int balance = quiesce(-SCORE_INF, SCORE_INF, 0, true);
  if (std::abs(balance) > 400) {
    return 0;
  }
  std::string fens[1024];
  int scores[1024];
  int maxmove = 0;
  bool finished = false;
  int wincount = 0;
  int drawcount = 0;
  while (!finished) {
    int color = Bitboards.position & 1;
    int score = iterative();
    if (((Bitboards.position >> 1) < 40) && (((bestmove >> 16) & 1) == 0) &&
        (Bitboards.checkers(color) == 0ULL) && (abs(score) < SCORE_WIN)) {
      fens[maxmove] = Bitboards.getFEN();
      scores[maxmove] = score * (1 - 2 * color);
      maxmove++;
    }
    if (bestmove == 0) {
      std::cout << "Null best move? mitigating by using proper null move \n";
      Bitboards.makenullmove();
    } else {
      Bitboards.makemove(bestmove, 0);
    }
    if (abs(score) >= 1000) {
      wincount++;
    } else {
      wincount = 0;
    }
    if (abs(score) <= 15 && maxmove >= 40) {
      drawcount++;
    } else {
      drawcount = 0;
    }
    if (wincount >= 5) {
      finished = true;
      if (score * (1 - 2 * color) >= 1000) {
        result = "1.0";
      } else {
        result = "0.0";
      }
    } else if (drawcount >= 8) {
      finished = true;
      result = "0.5";
    } else if (Bitboards.twokings()) {
      finished = true;
      result = "0.5";
    } else if (Bitboards.bareking(color)) {
      finished = true;
      if (color == 0) {
        result = "0.0";
      } else {
        result = "1.0";
      }
    } else if (Bitboards.repetitions() >= 2) {
      finished = true;
      result = "0.5";
    } else if (Bitboards.generatemoves(color ^ 1, 0, moves) == 0) {
      finished = true;
      if (color == 0) {
        result = "1.0";
      } else {
        result = "0.0";
      }
    } else if (Bitboards.halfmovecount() >= 140) {
      finished = true;
      result = "0.5";
    } else if (maxmove >= 1000) {
      finished = true;
      result = "0.5";
    }
    if (!finished && bestmove > 0) {
      eval.init(Bitboards);
    }
  }
  for (int i = 0; i < maxmove; i++) {
    dataoutput << fens[i] << " | " << scores[i] << " | " << result << "\n";
  }
  return maxmove;
}
int Searcher::datagenautoplayoranjformat(std::ostream &output) {
  resetauxdata();
  int seed = mt() % 360;
  Bitboards.parseFEN(get129600FEN(seed, seed));
  int result;
  int moves[maxmoves];
  for (int i = 0; i < 8; i++) {
    int num_moves = Bitboards.generatemoves(i & 1, 0, moves);
    if (num_moves == 0) {
      return 0;
    }
    int rand_move = mt() % num_moves;
    Bitboards.makemove(moves[rand_move], 0);
  }
  eval.init(Bitboards);
  if (Bitboards.generatemoves(0, 0, moves) == 0) {
    return 0;
  }
  int balance = quiesce(-SCORE_INF, SCORE_INF, 0, true);
  if (std::abs(balance) > 400) {
    return 0;
  }
  Oranjformat game;
  game.initialize(Bitboards, 0);
  bool finished = false;
  int wincount = 0;
  int drawcount = 0;
  int ply = 0;
  while (!finished && !datagenStop.load(std::memory_order_relaxed)) {
    int color = Bitboards.position & 1;
    int score = iterative();
    if (datagenStop.load(std::memory_order_relaxed)) {
      return 0;
    }
    // Filter criteria: best (next) move non-capture, score not mate score, not
    // in check, halfmove less than 40
    game.push(bestmove, score * (1 - 2 * color));
    if (bestmove == 0) {
      std::cout << "Null best move? mitigating by using proper null move \n";
      Bitboards.makenullmove();
    } else {
      Bitboards.makemove(bestmove, 0);
    }
    ply++;
    if (abs(score) >= 1000) {
      wincount++;
    } else {
      wincount = 0;
    }
    if (abs(score) <= 15 && ply >= 40) {
      drawcount++;
    } else {
      drawcount = 0;
    }
    if (wincount >= 5) {
      finished = true;
      if (score * (1 - 2 * color) >= 1000) {
        result = 2;
      } else {
        result = 0;
      }
    } else if (drawcount >= 8) {
      finished = true;
      result = 1;
    } else if (Bitboards.twokings()) {
      finished = true;
      result = 1;
    } else if (Bitboards.bareking(color)) {
      finished = true;
      if (color == 0) {
        result = 0;
      } else {
        result = 2;
      }
    } else if (Bitboards.repetitions() >= 2) {
      finished = true;
      result = 1;
    } else if (Bitboards.generatemoves(color ^ 1, 0, moves) == 0) {
      finished = true;
      if (color == 0) {
        result = 2;
      } else {
        result = 0;
      }
    } else if (Bitboards.halfmovecount() >= 140) {
      finished = true;
      result = 1;
    }
    if (bestmove > 0) {
      eval.init(Bitboards);
    }
  }
  if (!finished) {
    return 0;
  }
  game.writewithwdl(output, result);
  return game.positioncount();
}
void Searcher::bookgenautoplay(int lowerbound, int upperbound) {
  resetauxdata();
  int seed = mt() % 360;
  Bitboards.parseFEN(get129600FEN(seed, seed));
  int moves[maxmoves];
  for (int i = 0; i < 8; i++) {
    int num_moves = Bitboards.generatemoves(i & 1, 0, moves);
    if (num_moves == 0) {
      return;
    }
    int rand_move = mt() % num_moves;
    Bitboards.makemove(moves[rand_move], 0);
  }
  eval.init(Bitboards);
  if (Bitboards.generatemoves(0, 0, moves) == 0) {
    return;
  }
  bool finished = false;
  while (!finished) {
    int color = Bitboards.position & 1;
    searchlimits.softnodelimit = color ? 2048 : 8192;
    int score = iterative();
    if ((bestmove > 0) && (((bestmove >> 16) & 1) == 0) &&
        (Bitboards.checkers(color) == 0ULL) &&
        (normalize(abs(score)) <= upperbound) &&
        (normalize(abs(score)) >= lowerbound)) {
      dataoutput << Bitboards.getFEN() << "\n";
      std::cout << "success\n";
      finished = true;
    }
    if (bestmove == 0) {
      std::cout << "Null best move? mitigating by using proper null move \n";
      Bitboards.makenullmove();
    } else {
      Bitboards.makemove(bestmove, 0);
      eval.init(Bitboards);
    }
    if (Bitboards.twokings()) {
      finished = true;
    } else if (Bitboards.bareking(color)) {
      finished = true;
    } else if (Bitboards.repetitions() >= 2) {
      finished = true;
    } else if (Bitboards.generatemoves(color ^ 1, 0, moves) == 0) {
      finished = true;
    } else if (Bitboards.material() < 40) {
      finished = true;
    }
  }
}
void Engine::datagen(int n, int level, int softnodes, int hardnodes,
                     const std::string &outputPrefix) {
  searchlimits.softnodelimit = softnodes;
  searchlimits.hardnodelimit = hardnodes;
  searchlimits.softtimelimit = 0;
  searchlimits.hardtimelimit = 0;
  searchoptions.suppressoutput = true;
  searchoptions.evallevel = level;
  master.syncwith(*this);
  int64_t positions = 0;
  int games = 0;
  int shard = 0;
  std::ostringstream batch;
  batch.exceptions(std::ios::badbit | std::ios::failbit);
  auto nextPublish = std::chrono::steady_clock::now() + shardInterval;
  auto publish = [&]() {
    std::string output = outputPrefix + "-" + std::to_string(shard) + ".data";
    publishshard(output, batch.str());
    std::cout << (output + " " + std::to_string(positions) + "/" +
                  std::to_string(n) + " positions\n") << std::flush;
    ++shard;
    batch.str("");
    games = 0;
    nextPublish = std::chrono::steady_clock::now() + shardInterval;
  };
  while (positions < n && !datagenStop.load(std::memory_order_relaxed)) {
    int generated = master.datagenautoplayoranjformat(batch);
    if (generated > 0) {
      positions += generated;
      ++games;
    }
    if (games > 0 && (games == gamesPerShard ||
                      std::chrono::steady_clock::now() >= nextPublish)) {
      publish();
    }
  }
  if (games > 0) {
    publish();
  }
}

int Engine::rundatagen(int threads, int n, int level, int softnodes,
                       int hardnodes) {
  if (std::signal(SIGINT, stopdatagen) == SIG_ERR ||
      std::signal(SIGTERM, stopdatagen) == SIG_ERR) {
    throw std::runtime_error("Could not install datagen shutdown handlers");
  }

  auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::system_clock::now().time_since_epoch());
#ifdef _WIN32
  auto processId = GetCurrentProcessId();
#else
  auto processId = getpid();
#endif
  std::string prefix = "datagen-" + std::to_string(timestamp.count()) + "-" +
                       std::to_string(processId);
  std::cout << "Datagen output: " << prefix << "-*.data" << std::endl;

  std::vector<Engine> engines(threads);
  std::vector<std::thread> workers;
  workers.reserve(threads);
  std::atomic<bool> failed{false};
  try {
    for (int i = 0; i < threads && !datagenStop.load(std::memory_order_relaxed);
         ++i) {
      engines[i].startup();
      workers.emplace_back([&, i]() {
        try {
          engines[i].datagen(n, level, softnodes, hardnodes,
                             prefix + "-" + std::to_string(i));
        } catch (const std::exception &error) {
          failed = true;
          datagenStop.store(true, std::memory_order_relaxed);
          std::cerr << ("Datagen worker " + std::to_string(i) + ": " +
                        error.what() + "\n");
        }
      });
    }
  } catch (const std::exception &error) {
    failed = true;
    datagenStop.store(true, std::memory_order_relaxed);
    std::cerr << (std::string("Starting datagen workers: ") + error.what() +
                  "\n");
  }
  for (auto &worker : workers) {
    worker.join();
  }
  if (failed) {
    return EXIT_FAILURE;
  }
  if (datagenStop.load(std::memory_order_relaxed)) {
    std::cout << "Datagen stopped\n";
  }
  return EXIT_SUCCESS;
}
void Engine::bookgen(int lowerbound, int upperbound, int n,
                     std::string outputfile) {
  master.dataoutput.open(outputfile, std::ofstream::app);
  searchlimits.hardnodelimit = 65536;
  searchlimits.softtimelimit = 0;
  searchlimits.hardtimelimit = 0;
  searchoptions.suppressoutput = true;
  master.syncwith(*this);
  for (int i = 0; i < n; i++) {
    master.bookgenautoplay(lowerbound, upperbound);
    std::cout << i << "\n";
  }
}
void Engine::filter(int lowerbound, int upperbound, int softnodes,
                    int hardnodes, std::string inputfile,
                    std::string outputfile) {
  searchlimits.softnodelimit = softnodes;
  searchlimits.hardnodelimit = hardnodes;
  searchlimits.softtimelimit = 0;
  searchlimits.hardtimelimit = 0;
  searchoptions.suppressoutput = true;
  std::ifstream epdin;
  epdin.open(inputfile);
  std::ofstream epdout;
  epdout.open(outputfile);
  while (epdin) {
    std::string fen;
    getline(epdin, fen);
    if (fen == "") {
      return;
    }
    Bitboards.parseFEN(fen);
    int color = Bitboards.position & 1;
    master.syncwith(*this);
    int score = master.iterative();
    if (master.normalize(abs(score)) >= lowerbound &&
        master.normalize(abs(score)) <= upperbound) {
      epdout << fen << "\n";
    }
  }
}
