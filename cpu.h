#ifndef CPU_H
#define CPU_H

#include <iostream>
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <map>
#include <mutex>   // 引入互斥锁
#include <thread>  // 引入线程
#include <memory>  // 引入智能指针

// Y86-64 状态码 & 寄存器 ID & 条件码 (保持不变)
enum Stat { STAT_BUB=0, STAT_AOK=1, STAT_HLT=2, STAT_ADR=3, STAT_INS=4 };
enum RegID { RAX=0, RCX=1, RDX=2, RBX=3, RSP=4, RBP=5, RSI=6, RDI=7, R8=8, R9=9, R10=10, R11=11, R12=12, R13=13, R14=14, RNONE=0xF };
struct CC_t { bool zf=true, sf=false, of=false; };

// 内存分页常量
const long long PAGE_SIZE = 4096;
const long long PAGE_MASK = ~(PAGE_SIZE - 1);
using Page = std::array<uint8_t, PAGE_SIZE>;

// --- 1. 线程安全的共享内存类 ---
class SharedMemory {
public:
    // 线程安全的读写接口
    long long read(long long addr, int bytes, bool &error);
    void write(long long addr, long long val, int bytes, bool &error);
    
    // 辅助：加载程序时使用（非线程安全，仅在启动前调用）
    void raw_write_byte(long long addr, uint8_t byte);
    
    // 辅助：打印内存状态（用于最终输出）
    std::map<long long, long long> getNonZeroMemory();

private:
    std::unordered_map<long long, Page> page_table;
    std::mutex mem_mutex; // 保护 page_table 的互斥锁

    // 内部辅助
    uint8_t* getPageByte(long long addr, bool create_if_missing);
};

// --- 2. 单个 CPU 核心类 ---
class Core {
public:
    Core(int id, std::shared_ptr<SharedMemory> mem);
    
    // 设置入口点
    void setPC(long long entry_point);
    
    // 运行核心 (将在单独线程中调用)
    void run();
    
    // 获取核心最终状态 (用于输出)
    void printStateJSON(bool first_log);

private:
    int core_id;
    std::shared_ptr<SharedMemory> memory; // 指向共享内存的指针

    // 核心私有状态
    long long PC = 0; 
    std::array<long long, 15> reg; 
    CC_t cc;
    int stat = STAT_AOK;

    // 指令中间状态
    uint8_t iCode=0, iFun=0;
    int rA=RNONE, rB=RNONE;
    long long valC=0, valP=0;
    long long valA=0, valB=0, valE=0, valM=0;
    int srcA=RNONE, srcB=RNONE, dstE=RNONE, dstM=RNONE;
    bool Cnd=false;

    // 阶段函数
    int fetch();
    int decode();
    void execute();
    
    // 辅助
    void setCC(long long a, long long b, long long e, uint8_t f);
    bool checkCond(uint8_t f);
};

// --- 3. 多核模拟器管理类 ---
class MultiCoreSimulator {
public:
    MultiCoreSimulator(int num_cores = 1);
    void loadProgram(); // 加载程序到共享内存
    void start();       // 启动所有核心

private:
    std::shared_ptr<SharedMemory> shared_mem;
    std::vector<std::unique_ptr<Core>> cores;
};

#endif