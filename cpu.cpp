#include "cpu.h"
#include <iostream>
#include <sstream>
#include <iomanip>
#include <string>
#include <algorithm>
#include <vector>

using namespace std;

// --- 辅助工具 ---
int hex2int(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
}

// ==========================================
// 1. SharedMemory 实现 (线程安全)
// ==========================================
uint8_t* SharedMemory::getPageByte(long long addr, bool create_if_missing) {
    if (addr < 0) return nullptr;
    long long pageAddr = addr & PAGE_MASK;
    long long offset = addr & (PAGE_SIZE - 1);

    // 1. 查找现有页
    auto it = page_table.find(pageAddr);
    if (it != page_table.end()) return &(it->second[offset]);

    // 2. 如果查找失败，并且允许创建新页
    if (create_if_missing) {
        //插入新 Page
        Page& newPageRef = page_table[pageAddr]; 
        
        newPageRef.fill(0);
        
        // 返回新 Page 中目标偏移量的字节地址
        return &(newPageRef[offset]);
    }
    
    // 3. 查找失败且不允许创建，返回空
    return nullptr;
}

long long SharedMemory::read(long long addr, int bytes, bool &error) {
    std::lock_guard<std::mutex> lock(mem_mutex); // 加锁
    long long val = 0;
    error = false;
    for (int i = 0; i < bytes; ++i) {
        uint8_t* p = getPageByte(addr + i, false);
        if (addr + i < 0) { error = true; return 0; }
        long long b = p ? *p : 0;
        val |= (b << (8 * i));
    }
    return val;
}

void SharedMemory::write(long long addr, long long val, int bytes, bool &error) {
    std::lock_guard<std::mutex> lock(mem_mutex); // 加锁
    error = false;
    for (int i = 0; i < bytes; ++i) {
        if (addr + i < 0) { error = true; return; }
        uint8_t* p = getPageByte(addr + i, true);
        if (p) *p = (val >> (8 * i)) & 0xFF;
        else { error = true; return; }
    }
}

void SharedMemory::raw_write_byte(long long addr, uint8_t byte) {
    // 仅在加载程序时使用，不需要加锁（假设单线程加载）
    uint8_t* p = getPageByte(addr, true); // 传入 true，确保页被创建和初始化
    if (p) *p = byte;
}

std::map<long long, long long> SharedMemory::getNonZeroMemory() {
    // 通常在所有核心停止后调用，可以不加锁
    // std::lock_guard<std::mutex> lock(mem_mutex); 
    std::map<long long, long long> res;
    for (auto const& [pAddr, page] : page_table) {
        for (int off = 0; off < PAGE_SIZE; off += 8) {
            long long val = 0;
            for (int k = 0; k < 8; ++k) 
                val |= ((unsigned long long)page[off+k] << (8*k));
            if (val != 0) res[pAddr + off] = val;
        }
    }
    return res;
}

// ==========================================
// 2. Core 实现 (单周期逻辑)
// ==========================================

Core::Core(int id, std::shared_ptr<SharedMemory> mem) 
    : core_id(id), memory(mem) {
    reg.fill(0);
}

void Core::setPC(long long entry) { PC = entry; }

void Core::setCC(long long a, long long b, long long e, uint8_t f) {
    cc.zf = (e == 0); cc.sf = (e < 0);
    if (f == 0) cc.of = ((a<0)==(b<0)) && ((e<0)!=(a<0));
    else if (f == 1) cc.of = ((a<0)!=(b<0)) && ((e<0)!=(b<0));
    else cc.of = false;
}

bool Core::checkCond(uint8_t f) {
    bool z=cc.zf, s=cc.sf, o=cc.of;
    switch(f) {
        case 0: return true;
        case 1: return (s^o)|z;
        case 2: return s^o;
        case 3: return z;
        case 4: return !z;
        case 5: return !(s^o);
        case 6: return !(s^o)&!z;
        default: return false;
    }
}

int Core::fetch() {
    bool err = false;
    iCode=0; iFun=0; rA=RNONE; rB=RNONE; valC=0; valP=0;

    // 从共享内存读取
    long long instr = memory->read(PC, 1, err); // 只读1字节拿到icode
    if (err) { stat = STAT_ADR; return 0; }
    
    iCode = (instr >> 4) & 0xF;
    iFun = instr & 0xF;
    valP = PC + 1;

    bool needR = false, needC = false;
    switch(iCode) {
        case 2: case 6: case 0xA: case 0xB: needR = true; break;
        case 3: case 4: case 5: needR = true; needC = true; break;
        case 7: case 8: needC = true; break;
    }

    if (needR) {
        long long r = memory->read(valP, 1, err);
        rA = (r >> 4) & 0xF; rB = r & 0xF;
        valP += 1;
    }
    if (needC) {
        valC = memory->read(valP, 8, err);
        valP += 8;
    }

    if (err) { stat = STAT_ADR; return 0; }
    if (iCode == 0) stat = STAT_HLT;
    return 1;
}

int Core::decode() {
    srcA = RNONE; srcB = RNONE; dstE = RNONE; dstM = RNONE;
    switch(iCode) {
        case 2: srcA=rA; dstE=rB; break;
        case 3: dstE=rB; break;
        case 4: srcA=rA; srcB=rB; break;
        case 5: srcB=rB; dstM=rA; break;
        case 6: srcA=rA; srcB=rB; dstE=rB; break;
        case 8: srcB=RSP; dstE=RSP; break;
        case 9: srcA=RSP; srcB=RSP; dstE=RSP; break;
        case 0xA: srcA=rA; srcB=RSP; dstE=RSP; break;
        case 0xB: srcA=RSP; srcB=RSP; dstE=RSP; dstM=rA; break;
    }
    valA = (srcA == RNONE) ? 0 : reg[srcA];
    valB = (srcB == RNONE) ? 0 : reg[srcB];
    return 1;
}

void Core::execute() {
    long long aluA=0, aluB=0;
    uint8_t fun = iFun;
    
    switch(iCode) {
        case 2: aluA=valA; aluB=0; fun=0; break;
        case 3: aluA=valC; aluB=0; fun=0; break;
        case 4: case 5: aluA=valC; aluB=valB; fun=0; break;
        case 6: aluA=valA; aluB=valB; break;
        case 8: case 0xA: aluA=-8; aluB=valB; fun=0; break;
        case 9: case 0xB: aluA=8; aluB=valB; fun=0; break;
    }

    if (fun==0) valE = aluB + aluA;
    else if (fun==1) valE = aluB - aluA;
    else if (fun==2) valE = aluB & aluA;
    else valE = aluB ^ aluA;

    if (iCode==6) setCC(aluA, aluB, valE, iFun);
    Cnd = (iCode==2 || iCode==7) ? checkCond(iFun) : true;

    bool err = false;
    valM = 0;
    if (iCode==4 || iCode==0xA) memory->write(valE, valA, 8, err);
    else if (iCode==8) memory->write(valE, valP, 8, err);
    else if (iCode==5) valM = memory->read(valE, 8, err);
    else if (iCode==9 || iCode==0xB) valM = memory->read(valA, 8, err);

    if (dstE != RNONE) {
        if (iCode==2 && !Cnd) {} else reg[dstE] = valE;
    }
    if (dstM != RNONE) reg[dstM] = valM;

    if (err) { stat = STAT_ADR; return; }

    if (iCode==0) {} // Halt
    else if (iCode==7) PC = Cnd ? valC : valP;
    else if (iCode==8) PC = valC;
    else if (iCode==9) PC = valM;
    else PC = valP;
}

void Core::run() {
    // 多核模式下，可以决定是否打印日志。这里为了演示，简单打印启动信息
    // cout << "Core " << core_id << " started." << endl;
    
    bool first = true;
    cout << "[\n"; // 注意：多线程下直接 cout 可能导致输出混乱，这里假设单核运行测试逻辑不变

    while (stat == STAT_AOK) {
        if (!fetch()) break;
        if (!decode()) break;
        execute();
        
        // 只有 Core 0 负责打印 JSON (为了兼容测试脚本)
        // 实际上多核并发无法用原来的 test.py 测试，除非只启动1个核
        if (core_id == 0) {
            printStateJSON(first);
            first = false;
        }
        
        if (stat != STAT_AOK) break;
    }
    if (core_id == 0) cout << "\n]" << endl;
}

// 打印逻辑 (仅使用 Core 0 的状态 + 共享内存的状态)
void Core::printStateJSON(bool first) {
    if (!first) cout << ",\n";
    cout << "    {\n";
    cout << "        \"CC\": {\"OF\": " << cc.of << ", \"SF\": " << cc.sf << ", \"ZF\": " << cc.zf << "},\n";
    
    // 打印共享内存 (非零值)
    cout << "        \"MEM\": {\n";
    auto memMap = memory->getNonZeroMemory();
    int c=0, t=memMap.size();
    for (auto const& [addr, val] : memMap) {
        cout << "            \"" << addr << "\": " << val;
        if (++c < t) cout << ",\n"; else cout << "\n";
    }
    cout << "        },\n";

    cout << "        \"PC\": " << PC << ",\n";
    cout << "        \"REG\": {\n";
    const char* rn[] = {"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi","r8","r9","r10","r11","r12","r13","r14"};
    for(int i=0; i<15; ++i) {
        cout << "            \"" << rn[i] << "\": " << reg[i];
        if (i < 14) cout << ",\n"; else cout << "\n";
    }
    cout << "        },\n";
    cout << "        \"STAT\": " << stat << "\n";
    cout << "    }";
}

// 3. MultiCoreSimulator 实现

MultiCoreSimulator::MultiCoreSimulator(int num_cores) {
    shared_mem = std::make_shared<SharedMemory>();
    for (int i = 0; i < num_cores; ++i) {
        cores.push_back(std::unique_ptr<Core>(new Core(i, shared_mem)));
    }
}

void MultiCoreSimulator::loadProgram() {
    // 从 stdin 读取，写入共享内存
    string line;
    long long currentAddr = 0;
    while (getline(cin, line)) {
        stringstream ss(line);
        string segment, hexData;
        ss >> segment >> hexData;
        size_t addr_start = segment.find("0x");
        if (addr_start != string::npos) {
            currentAddr = stoll(segment.substr(addr_start + 2), nullptr, 16);
        } else continue;

        for (size_t i = 0; i < hexData.length(); i += 2) {
            int h = hex2int(hexData[i]);
            int l = hex2int(hexData[i+1]);
            shared_mem->raw_write_byte(currentAddr++, (h << 4) | l);
        }
    }
}

void MultiCoreSimulator::start() {
    // 简单起见，如果只有 1 个核 (默认测试)，直接在主线程运行
    // 这样可以完全兼容原来的 test.py
    if (cores.size() == 1) {
        cores[0]->run();
        return;
    }

    // 多核模式：启动线程
    std::vector<std::thread> threads;
    for (auto& core : cores) {
        threads.emplace_back(&Core::run, core.get());
    }

    // 等待所有核心完成
    for (auto& t : threads) {
        if (t.joinable()) t.join();
    }
}

int main() {
    // 创建单核以通过测试
    // 如果想测试多核，可以修改这里，比如 MultiCoreSimulator sim(4);
    MultiCoreSimulator sim(1); 
    sim.loadProgram();
    sim.start();
    return 0;
}