#include "board.h"
#include "consts.h"
#include "eval/nnue/nnue.h"
#include "history.h"
#include "search.h"
#include "tt.h"
#include <chrono>
#include <thread>
#include <time.h>
#pragma once
extern std::string proto;
extern int quiet_reductions[maxmaxdepth][maxmoves];
extern std::chrono::time_point<std::chrono::steady_clock> start;
extern std::string inputfile;
class Engine {
  int TTsize = 2097152;
  std::vector<TTentry> TT;
  Board Bitboards;
  EvalParams weights;
  bool gosent = false;
  std::atomic<bool> stopsearch = ATOMIC_VAR_INIT(false);
  abinfo searchstack[maxmaxdepth + 32];
  int pvtable[maxmaxdepth + 1][maxmaxdepth + 1];
  int bestmove = 0;
  Limits searchlimits;
  Options searchoptions;
  std::vector<int> rootmoves;
  std::random_device rd;
  std::mt19937 mt;
  std::ofstream dataoutput;
  int threads = 1;
  std::unique_ptr<PaddedNodeCount[]> threadnodecounts;
  Searcher master;
  void initializett();
  void setthreadcount(int count);
  void sethashsize(int megabytes);
  void setevallevel(int level);
  void runsearch(bool updateBoard);
  void datagen(int n, int level, int softnodes, int hardnodes,
               const std::string &outputPrefix);

public:
  friend class Searcher;
  void startup();
  void bench();
  void spawnworker(int threadIndex);
  void evalscale(int level, std::string inputfile);
  static int rundatagen(int threads, int n, int level, int softnodes,
                        int hardnodes);
  void bookgen(int lowerbound, int upperbound, int n, std::string outputfile);
  void filter(int lowerbound, int upperbound, int softnodes, int hardnodes,
              std::string inputfile, std::string outputfile);
  void uci();
  void xboard();
};

bool iscapture(int notation);
void initializelmr();
