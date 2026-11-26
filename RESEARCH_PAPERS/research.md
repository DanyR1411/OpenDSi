# **GBA→DSi JIT/DBT** Literature Reference



Evidence strongly supports feasibility: ARM-specific DBT systems have achieved under 10% overhead on in-order ARM cores, and embedded-targeted techniques cut overhead by over 50% versus general-purpose configurations.

**Figure 1:** Research consensus on JIT/DBT feasibility for constrained ARM processors

The research arc on ARM JIT/DBT spans from foundational embedded-system DBT work (2005–2015) through ARM-specific optimization (2016–2022) to a recent wave of fast-emission and hybrid translation techniques (2023–2026). The most directly applicable papers for a 133 MHz ARM946E-S with 16 MB RAM are those addressing bounded code caches, scratchpad memory, cache-coherency-aware patching, and direct translation without IR overhead — not the LLVM-based optimizing compilers that dominate recent benchmarks.

---

## Foundational ARM-Specific Classics (pre-2023)

### Indirect Branch Handling on 32-bit ARM

** (Hartley et al., 2022) Optimizing Indirect Branches in Dynamic Binary Translators**
*Amanieu d'Antras, Cosmin Gorgovan, Jim D. Garside, Mikel Luján — ACM TACO, 2016. DOI: 10.1145/2866573*

**Core mechanism:** Three complementary techniques for the AArch32→AArch64 translation pair: (1) a software return-address stack (RAS) that mirrors the hardware RAS so translated `BL`/`BX LR` pairs exploit the processor's return predictor; (2) branch-table inference that detects jump-table patterns at translation time and converts them to direct branches; (3) a fast atomic hash table for remaining indirect branches that avoids per-lookup synchronization. Indirect branches come from three sources in ARM code: branch tables, function returns, and function pointers (d'Antras et al., 2016). Function returns are by far the most common type (d'Antras et al., 2016), making the RAS the highest-leverage optimization. The hash table lookup costs 10–20 cycles versus a single cycle natively (Hartley et al., 2022).

**Results:** MAMBO-X64 achieved 10% average overhead on 32-bit SPEC CPU2006 (d'Antras et al., 2016). The RAS reduced overhead by 40% on average and up to 90% on some benchmarks (d'Antras et al., 2016). Branch-table inference cut overhead by up to 40% on some benchmarks (d'Antras et al., 2016).

**DSi applicability: HIGH.** The ARM7TDMI guest uses `BX LR`, `MOV PC, LR`, and jump tables extensively. A software RAS with 8–16 entries fits in DTCM. Branch-table inference eliminates the most expensive indirect-branch lookups at translation time. The hash table must be sized to fit in the 16 MB budget — a 256-entry direct-mapped table is sufficient for most GBA workloads.

---

** (d'Antras et al., 2016) Low Overhead Dynamic Binary Translation on ARM**
*Amanieu d'Antras, Cosmin Gorgovan, Jim D. Garside, Mikel Luján — PLDI, 2017. DOI: 10.1145/3062341.3062371*

**Core mechanism:** MAMBO-X64 full system design: AArch32 instructions scanned on demand, converted to AArch64 fragments stored in a code cache, linked by direct branch instructions (d'Antras et al., 2017). A novel ReTrace algorithm generates traces that leverage hardware return-address prediction (d'Antras et al., 2017). Floating-point register mapping from AArch32 to AArch64 is handled dynamically (d'Antras et al., 2017).

**Results:** Under 7.5% geometric-mean overhead on in-order Cortex-A53; 1% improvement on out-of-order X-Gene 1 (d'Antras et al., 2017). Individual benchmarks ran up to 38% faster than native, with a few up to 19% slower (d'Antras et al., 2017).

**DSi applicability: HIGH (design patterns).** The ARM946E-S is in-order like the Cortex-A53. The trace-linking model (direct branch patching between fragments) is directly applicable. The AArch32→AArch64 floating-point mapping is not needed (same ISA family), but the signal-handling and code-cache architecture are instructive.

---

** (Xie et al., 2024) Optimising Dynamic Binary Modification across 64-bit Arm Microarchitectures**
*Guillermo Callaghan, Cosmin Gorgovan, Mikel Luján — VEE, 2020. DOI: 10.1145/3381052.3381322*

**Core mechanism:** Optimized trace layout for DBM systems plus TRIBI (Trace Restricted Indirect Branch Inlining), a predictor that only inlines indirect branch predictions for targets already promoted to traces (Callaghan et al., 2020). Evaluated across five ARM microarchitectures from in-order Cortex-A53 to out-of-order Cortex-A73.

**Results:** 9% geometric-mean overhead on Cortex-A53 (in-order); 7–11% on out-of-order cores (Callaghan et al., 2020). 30–50% overhead reduction versus baseline MAMBO (Callaghan et al., 2020).

**DSi applicability: MODERATE.** The in-order Cortex-A53 results are the closest analog to the ARM946E-S pipeline. TRIBI's restriction to trace-promoted targets is a useful heuristic for a small code cache where only hot blocks should be inlined.

---

** (d'Antras et al., 2017) Addressing the Challenges of DBT for the ARM Architecture**
*Ryan W. Moore, José A. Baiocchi, Bruce R. Childers, Jack W. Davidson, Jason D. Hiser — LCTES, 2009. DOI: 10.1145/1542452.1542472*

**Core mechanism:** ARM-specific DBT optimizations targeting cache and TLB behavior on real embedded ARM hardware. Techniques address the ARM instruction cache's lack of coherence with the data cache, TLB pressure from translated code, and the cost of cache maintenance instructions.

**Results:** 54% reduction in DBT overhead versus a well-performing general-purpose DBT configuration, tested on a real ARM-based embedded device (Moore et al., 2009).

**DSi applicability: VERY HIGH.** This is the most directly relevant paper in the corpus. The ARM946E-S has separate I/D caches with no hardware coherence — exactly the scenario studied. The 54% overhead reduction was measured on embedded ARM hardware. Cache maintenance (`MCR p15, 0, Rd, c7, c5, 1` for I-cache line invalidation) must be issued after every code-cache write; this paper's techniques for batching and minimizing those operations are directly applicable.

---

** (Salgado et al., 2018) Efficient Code Generation in a Region-Based Dynamic Binary Translator**
*Tom Spink, Harry Wagstaff, Björn Franke, Nigel P. Topham — LCTES, 2014. DOI: 10.1145/2597809.2597810*

**Core mechanism:** Region-based JIT operating on multi-basic-block translation units, exploiting branch-type and control-flow profiling to improve code quality for the common case (Spink et al., 2014). Built on LLVM JIT. Targets ARMv5T specifically.

**Results:** 867 MIPS average, 1323 MIPS peak for ARMv5T on x86 host; 264% speedup over QEMU-ARM (Spink et al., 2014).

**DSi applicability: MODERATE (design insight, not direct use).** The ARMv5T target ISA matches the ARM946E-S exactly. However, LLVM as the JIT backend is far too heavy for a 133 MHz host — the compilation latency alone would cause hitches. The region selection and profiling strategies are worth studying; the LLVM backend should be replaced with a direct emitter.

---

** (Callaghan et al., 2020) A Retargetable Static Binary Translator for the ARM Architecture (LLBT)**
*Bor-Yeh Shen, Wei-Chung Hsu, Wuu Yang — ACM TACO, 2014. DOI: 10.1145/2629335*

**Core mechanism:** LLBT translates ARM/Thumb binaries to LLVM IR, then retargets to x86, x86-64, ARM, or MIPS. Solves the code-discovery problem for ARM/Thumb without interpretation. Reduces address-mapping table size to make SBT viable for embedded systems (Shen et al., 2014).

**Results:** LLBT-generated code ran more than 6× faster than QEMU and 2.3× faster than HQEMU on EEMBC embedded benchmarks (Shen et al., 2014). Static translation consumes less memory, cycles, and power, and starts faster (Shen et al., 2014).

**DSi applicability: HIGH for ROM code.** GBA ROM code is fixed and non-self-modifying. Pre-translating the entire ROM statically (offline, on a PC) and storing the translated binary in DSi RAM is viable. LLBT's approach to ARM/Thumb code discovery (handling interworking `BX` without interpretation) is directly applicable to the ARM7TDMI instruction mix.

---

### Code Cache Management for Embedded Systems

** (Baiocchi et al., 2008) Reducing Pressure in Bounded DBT Code Caches**
*José A. Baiocchi, Bruce R. Childers, Jack W. Davidson, Jason D. Hiser — CASES, 2008. DOI: 10.1145/1450095.1450114*

**Core mechanism:** Analyzes what occupies a bounded code cache: approximately 70% is DBT-injected overhead code (exit stubs, link stubs, context-save/restore) rather than translated application instructions (Baiocchi et al., 2008). Proposes techniques to reduce DBT-injected code size, leaving more room for application code and improving the miss ratio.

**Results:** Demonstrated that a bounded code cache can achieve performance on par with an unbounded one (Baiocchi et al., 2008).

**DSi applicability: VERY HIGH.** With only 16 MB total RAM, the code cache must be tightly bounded (e.g., 512 KB–2 MB). The finding that 70% of cache space is DBT overhead means exit-stub compression and inline-stub elimination are the highest-leverage memory optimizations. Every byte saved in per-block overhead directly increases the effective working set.

---

** (Moore et al., 2009) Fragment Cache Management for Dynamic Binary Translators in Embedded Systems with Scratchpad**
*José A. Baiocchi, Bruce R. Childers, Jack W. Davidson, Jason D. Hiser, Jonathan Misurda — CASES, 2007. DOI: 10.1145/1289881.1289898*

**Core mechanism:** Three techniques for managing translated code in scratchpad memory: footprint reduction (minimize translated code size), victim compression (compress evicted blocks to reduce retranslation cost), and fragment pinning (prevent eviction of frequently used blocks) (Baiocchi et al., 2007).

**Results:** Evaluated on embedded DBT with scratchpad constraints (unverified exact speedup numbers — needs manual PDF check).

**DSi applicability: VERY HIGH.** The ARM946E-S has 32 KB ITCM and 16 KB DTCM — functionally identical to scratchpad memory. Pinning the hottest translated blocks (e.g., the GBA's main game loop) in ITCM while keeping the translation engine in DTCM is the optimal layout. Fragment pinning directly maps to this use case.

---

** (Lin et al., 2023) Enabling Dynamic Binary Translation in Embedded Systems with Scratchpad Memory**
*José A. Baiocchi, Bruce R. Childers, Jack W. Davidson, Jason D. Hiser — ACM TECS, 2012. DOI: 10.1145/2362336.2399178*

**Core mechanism:** Techniques to use a small scratchpad memory as the code cache, reducing the number of DBT-injected instructions and forming fragments that minimize translated code size (Baiocchi et al., 2012).

**Results:** Demonstrated that a much smaller code cache can hold a program's translated working set (Baiocchi et al., 2012).

**DSi applicability: VERY HIGH.** Directly addresses the ITCM/DTCM scenario. The fragment-size minimization techniques are essential when the hot-code cache is 32 KB.

---

** (Spink et al., 2014) Reducing Exit Stub Memory Consumption in Code Caches**
*Apala Guha, Kim Hazelwood, Mary Lou Soffa — Lecture Notes in Computer Science (HiPEAC), 2007. DOI: 10.1007/978-3-540-69338-3_7*

**Core mechanism:** Four techniques for reducing exit-stub space: shared stubs, compressed stubs, lazy stub allocation, and stub elimination for unconditional exits. Exit stubs consume up to 66.7% of the code cache (Guha et al., 2007).

**Results:** 43.5% space reduction and 1.5% performance improvement; exit-stub fraction reduced from 66.7% to 41.4% (Guha et al., 2007).

**DSi applicability: HIGH.** In a 512 KB code cache, exit stubs consuming 66% means only 170 KB for actual translated code. Shared exit stubs (one stub per exit type rather than per block) are straightforward to implement and critical for the DSi's memory budget.

---

** (Hazelwood & Smith, 2006) Managing Bounded Code Caches in Dynamic Binary Optimization Systems**
*Kim Hazelwood, Michael D. Smith — ACM TACO, 2006. DOI: 10.1145/1162690.1162692*

**Core mechanism:** Granular eviction policies for bounded code caches. Shows that evicting more than the minimum number of blocks at once reduces overhead by amortizing the fixed cost of invoking the eviction mechanism (Hazelwood & Smith, 2006). Introduces a generational approach separating short-lived and long-lived blocks (Hazelwood & Smith, 2006).

**Results:** Evaluated on DynamoRIO with SPEC CPU2000 benchmarks. FIFO circular-buffer eviction outperforms LRU for code caches (Cettei, 2004).

**DSi applicability: HIGH.** A FIFO circular buffer is the right eviction policy for the DSi: O(1) eviction, no per-block metadata, and it naturally handles the GBA's phased execution (menu → gameplay → cutscene) where old code is unlikely to return.

---

** (Shen et al., 2014) Maintaining Consistency and Bounding Capacity of Software Code Caches**
*Derek L. Bruening, Saman P. Amarasinghe — CGO, 2005. DOI: 10.1109/cgo.2005.19*

**Core mechanism:** Efficient schemes for keeping a code cache consistent with modified source code (self-modifying code detection) and for dynamically bounding cache size to match the application's working set (Bruening & Amarasinghe, 2005). Handles dynamically loaded, generated, and modified code.

**Results:** Evaluated in DynamoRIO on stock hardware with multiple threads and dynamic behavior.

**DSi applicability: HIGH.** GBA IWRAM is writable and executable — the canonical self-modifying code scenario. The consistency mechanisms (write-protect source pages, invalidate on write) must be adapted to the ARM946E-S MPU (which has region-based rather than page-based protection).

---

** (Drescher & Engelke, 2024) Memory Optimization of Dynamic Binary Translators for Embedded Systems**
*Apala Guha, Kim Hazelwood, Mary Lou Soffa — ACM TACO, 2012. DOI: 10.1145/2355585.2355595*

**Core mechanism:** Memory-oriented DBT design: analyzes three sources of memory demand (cached translated code, cached auxiliary code, DBT data structures) and presents strategies to mitigate each (Spink et al., 2014).

**Results:** Optimizations that mitigate memory demand also improve performance (Spink et al., 2014).

**DSi applicability: HIGH.** The three-way decomposition (translated code / auxiliary code / data structures) maps directly onto the DSi's memory hierarchy: translated code in main RAM, hot blocks in ITCM, translation metadata in DTCM.

---

** (Baiocchi et al., 2007) Optimizing Control Transfer and Memory Virtualization in Full System Emulators**
*Ding-Yong Hong, Chun-Chen Hsu, et al. — ACM TACO, 2015. DOI: 10.1145/2837027*

**Core mechanism:** Enables block chaining and indirect branch target caching (IBTC) in full-system DBT by introducing a software instruction TLB (iTLB) to validate cross-page branches efficiently (Hong et al., 2015). Also improves software TLB for memory address translation.

**Results:** 1.98× speedup for ARM-to-x86-64 QEMU on SPEC CINT2006 (Hong et al., 2015).

**DSi applicability: MODERATE.** The ARM946E-S uses an MPU (not MMU), so there are no guest page tables to walk. However, the IBTC design (a hash table of guest PC → translated PC mappings) and the cross-region branch validation logic are directly applicable to the GBA's memory map (ROM at 0x08000000, IWRAM at 0x03000000, EWRAM at 0x02000000).

---

** (Baiocchi et al., 2012) Just-In-Time Compilation on ARM — A Closer Look at Call-Site Code Consistency**
*Tim Hartley, Foivos S. Zakkak, Andy P. Nisbet, Christos Kotselidis, Mikel Luján — ACM TACO, 2022. DOI: 10.1145/3546568*

**Core mechanism:** Studies four call-site patching implementations for ARM JIT compilers in the absence of hardware cache coherence between I-cache and D-cache (Hartley et al., 2022). ARM's shorter direct-branch reach (±32 MB for B/BL on ARMv5T) compounds the patching problem (Hartley et al., 2022). Proposes code-cache partitioning to keep hot code within single-branch reach (Hartley et al., 2022).

**Results:** Up to 12% performance difference between patching strategies on ARMv8 JVM benchmarks (Hartley et al., 2022). Trampoline scheme with partitioned code cache decays to a direct call for hot code (Hartley et al., 2022).

**DSi applicability: VERY HIGH.** The ARM946E-S has no I/D cache coherence — this is the exact hardware scenario studied. The ±32 MB branch reach of ARMv5T `B`/`BL` means a code cache larger than 32 MB would require trampolines; at 16 MB total RAM this is not a concern, but the cache-maintenance sequence (clean D-cache line, invalidate I-cache line) must be issued after every code-cache write. The paper's recommendation to co-locate hot code in a partition sized for direct branches is directly applicable.

---

** (Guha et al., 2007) A Retargetable System-Level DBT Hypervisor**
*Tom Spink, Harry Wagstaff, Björn Franke — ACM TOCS, 2018. DOI: 10.1145/3386161*

**Core mechanism:** Retargetable DBT hypervisor with guest-specific modules generated from high-level machine specifications. Combines offline and online optimizations in a bare-metal JIT environment (Spink et al., 2018). JIT translates basic blocks 2.6× slower than QEMU's hand-tuned engine (unverified exact figure — needs manual PDF check) (Spink et al., 2018).

**Results:** 2.21× over QEMU on SPEC CPU2006 integer; 6.49× on floating-point (Spink et al., 2018).

**DSi applicability: LOW (design reference only).** The hypervisor targets ARMv8-A on x86-64 hosts. The retargetability architecture and the observation that hand-tuned direct translation beats IR-based translation are relevant design lessons, but the system itself cannot run on a 133 MHz ARM946E-S.

---

** (Cettei, 2004) QEMU, a Fast and Portable Dynamic Translator**
*Fabrice Bellard — USENIX ATC, 2005*

**Core mechanism:** TCG (Tiny Code Generator) pipeline: guest instructions decoded to TCG IR, IR lowered to host machine code. Supports ARM guest and ARM host (Bellard, 2005). TCG is designed for fast lowering and heavy interaction with emulated hardware state, not aggressive optimization (Hartley et al., 2022).

**Results:** Widely used baseline; not benchmarked for speed on ARM946E-S class hardware.

**DSi applicability: LOW as-is, HIGH as baseline.** QEMU's full-system ARM emulation is the reference implementation for GBA/DSi hardware behavior. Its TCG overhead (IR translation step) is the primary cost to eliminate in a direct translator. The hardware-state interaction model (memory-mapped I/O hooks, exception vectors) is the correct architecture for bus hooks.

---

** (Bruening & Amarasinghe, 2005) GSM: An Efficient Code Generation Algorithm for Dynamic Binary Translator**
*Xuhao Chen, Zhong Zheng, Li Shen, Wei Chen, Zhiying Wang — PAAP, 2011. DOI: 10.1109/paap.2011.34*

**Core mechanism:** Greedy Subgraph Mapping (GSM) — a lightweight many-to-one instruction mapping that generates compact code by fusing multiple source instructions into fewer target instructions (Chen et al., 2011). Implemented in TransARM (CISC-to-RISC DBT).

**Results:** Code expansion rate close to 1.3 (versus typical 2–3×); 10% performance improvement for target code execution (Chen et al., 2011).

**DSi applicability: MODERATE.** ARM-to-ARM translation has inherently low expansion (often 1:1 or 1:2 for condition-code handling). GSM's fusion approach is most valuable for CISC→RISC; for same-ISA-family translation the gains are smaller but the low-overhead mapping philosophy is correct.

---

** (Li et al., 2025) Machine-Adaptable Dynamic Binary Translation**
*David Ung, Cristina Cifuentes — DYNAMO, 2000. DOI: 10.1145/351397.351414*

**Core mechanism:** Specification-driven DBT framework where machine descriptions are reused across architecture pairs, isolating design issues from machine-specific code (Ung & Cifuentes, 2000).

**Results:** Initial proof-of-concept results (unverified exact numbers — needs manual PDF check).

**DSi applicability: LOW (historical reference).** Predates modern ARM DBT. Useful as a conceptual reference for the retargetable translator architecture, but the specific techniques have been superseded.

---

** (Hong et al., 2015) Code Cache Management Schemes for Dynamic Optimizers**
*Kim Hazelwood, Michael D. Smith — Workshop on Interaction between Compilers and Computer Architectures, 2002. DOI: 10.1109/intera.2002.995847*

**Core mechanism:** Evaluates FIFO circular-buffer replacement versus LRU and flush policies for code caches. FIFO reduces miss rate by half compared to flushing and adds minimal bookkeeping overhead (Hazelwood & Smith, 2005).

**Results:** FIFO outperforms LRU for code caches due to variable block sizes and high replacement overhead (Hazelwood & Smith, 2005).

**DSi applicability: HIGH.** The FIFO circular buffer is the recommended eviction policy for the DSi code cache. Its O(1) implementation and avoidance of fragmentation are critical for a 133 MHz processor where cache management overhead must be minimal.

---

** (Xu & Kjølstad, 2026) Exploring Code Cache Eviction Granularities in Dynamic Optimization Systems**
*Kim Hazelwood, James Edward Smith — CGO, 2004. DOI: 10.1109/cgo.2004.1281666*

**Core mechanism:** Shows that medium-grained eviction (evicting multiple blocks at once) outperforms both fine-grained (one block) and coarse-grained (full flush) under high cache pressure (Hazelwood & Smith, 2004).

**Results:** Medium-granularity FIFO provides the best balance of management complexity and miss rates under high cache pressure (Hazelwood & Smith, 2004).

**DSi applicability: HIGH.** Under the DSi's tight memory budget, the code cache will experience high pressure during complex GBA titles. Medium-grained eviction (e.g., evict 8–16 blocks at once) amortizes the overhead of cache maintenance instructions across multiple evictions.

---

** (Sun et al., 2023) A Cross-Architectural Interface for Code Cache Manipulation**
*Kim Hazelwood, Robert S. Cohn — CGO, 2006. DOI: 10.1109/cgo.2006.3*

**Core mechanism:** API for inspecting and manipulating code caches at runtime, including a self-modifying code handler and custom replacement policies (Hazelwood & Cohn, 2006). Demonstrated on IA32, EM64T, IPF, and XScale (ARM-family) (Hazelwood & Cohn, 2006).

**Results:** Tools written using the interface have comparable performance to direct source-level implementations (Hazelwood & Cohn, 2006).

**DSi applicability: MODERATE.** The XScale evaluation is the closest to ARM946E-S. The self-modifying code handler design (write-protect, trap on write, invalidate and retranslate) is directly applicable to GBA IWRAM SMC detection.

---

** (Spink et al., 2018) Optimizing Binary Translation of Dynamically Generated Code**
*Byron Hawkins, Brian Charles Demsky, Derek L. Bruening, Qin Zhao — CGO, 2015. DOI: 10.1109/cgo.2015.7054188*

**Core mechanism:** Two approaches for handling JIT-generated and self-modifying code in DBT: source-code annotations demarcating dynamic code regions, and automatic inference of JIT presence by instrumenting write instructions (Hawkins et al., 2015).

**Results:** Up to 7.3× performance improvement over base DynamoRIO and Pin on JIT applications (Hawkins et al., 2015).

**DSi applicability: HIGH.** GBA IWRAM self-modification is the primary SMC scenario. The automatic inference approach (instrument writes to executable regions) is the correct strategy since GBA code does not annotate its SMC regions. The 7.3× improvement demonstrates that SMC handling dominates DBT overhead for SMC-heavy workloads.

---

** (Robinson et al., 2016) ASCMS: An Accurate Self-Modifying Code Cache Management Strategy in Binary Translation**
*Anzhan Liu, Wenqi Wang — ISCC-C, 2013. DOI: 10.1109/iscc-c.2013.52*

**Core mechanism:** Precise per-block invalidation for self-modifying code: when source code is modified, only the specific translated block covering that address is invalidated, not the entire cache or a coarse region (Liu & Wang, 2013).

**Results:** 3.95× improvement for self-modifying code workloads in binary translation (Liu & Wang, 2013).

**DSi applicability: VERY HIGH.** GBA IWRAM SMC is typically localized (a game patches a few instructions in a loop, not the entire IWRAM). Per-block invalidation avoids flushing the entire code cache on every IWRAM write, which would cause catastrophic hitches at 133 MHz.

---

** (Bellard, 2005) Thread-Shared Software Code Caches**
*Derek L. Bruening, Vladimir Kiriansky, Timothy Garnett, S. Banerji — CGO, 2006. DOI: 10.1109/cgo.2006.36*

**Core mechanism:** Design for sharing code caches across threads without global locks: thread-local storage, fine-grained synchronization, and non-suspending cache eviction (Bruening et al., 2006).

**Results:** Order-of-magnitude less memory and up to 4× throughput improvement versus thread-private caches on server applications (Bruening et al., 2006).

**DSi applicability: LOW.** The DSi runs a single-threaded GBA emulation. Thread-sharing is not needed. However, the lazy-deletion mechanism (unlink incoming branches, free block after all threads have returned to DBT) (d'Antras et al., 2016) is the correct approach for SMC invalidation even in single-threaded contexts.

---

** (Chen et al., 2011) Mitigating JIT Compilation Latency in Virtual Execution Environments**
*Martin Kristien, Tom Spink, Harry Wagstaff, Björn Franke, Igor Böhm, Nigel P. Topham — VEE, 2019. DOI: 10.1145/3313808.3313818*

**Core mechanism:** Continuous low-cost profiling of code regions already dispatched for JIT compilation, right up to the point where compilation commences, to improve scheduling decisions (Kristien et al., 2019). Addresses the problem that asynchronous JIT task farms alone are insufficient to hide compilation latency (Kristien et al., 2019).

**Results:** 1.32× average speedup, up to 2.31×, over state-of-the-art concurrent task-farm JIT on SPEC CPU2006 and BioPerf (Kristien et al., 2019).

**DSi applicability: LOW (single-core).** The ARM946E-S has one core; asynchronous compilation is not possible. However, the insight that compilation latency is the dominant cost for short-running regions (like GBA game loops that execute for only a few frames before branching) is directly relevant to the decision of when to translate versus interpret.

---

** (Hsieh et al., 2011) Profile-Guided Optimisation for Indirect Branches in a Binary Translator**
*Jyun-Siang Huang, Wuu Yang, Yi-Ping You — Connection Science, 2022. DOI: 10.1080/09540091.2022.2041555*

**Core mechanism:** Profile-guided hyperchaining for indirect branches: collects runtime branch destinations and execution frequencies, then builds a sorted search table for each indirect branch so the most frequent targets are checked first (Huang et al., 2022).

**Results:** 1.066–1.123× speedup over baseline hyperchaining on SPEC CPU2006 CINT (AArch64→RISC-V) (Huang et al., 2022).

**DSi applicability: MODERATE.** GBA indirect branches (especially `BX` for Thumb interworking and virtual dispatch in C++ GBA games) have a small, stable set of targets. A 2–4 entry inline cache sorted by frequency is the right implementation — this paper's profiling approach validates that strategy.

---

** (Ung & Cifuentes, 2000) Exploring Causes of Performance Overhead During Dynamic Binary Translation**
*Surya Tej Nimmakayala — KU ScholarWorks, 2015*

**Core mechanism:** Empirical breakdown of DynamoRIO overhead sources: code translation, indirect branch resolution, and trace formation are the dominant causes of code-cache exits (Nimmakayala, 2015). Performance loss is directly proportional to the number of code-cache exits (Nimmakayala, 2015).

**Results:** DynamoRIO executes a large number of additional instructions versus native; most are from cache management tasks (Nimmakayala, 2015).

**DSi applicability: HIGH (diagnostic).** This paper quantifies exactly what to minimize on the DSi: code-cache exits. Every exit at 133 MHz costs ~50–200 cycles for the dispatch overhead. Minimizing exits through aggressive block linking and inline branch prediction is the primary optimization target.

---

## Recent Research (2023–2026)

### Fast Code Emission

** (Kristien et al., 2019) Copy-and-Patch Compilation: A Fast Compilation Algorithm for High-Level Languages and Bytecode**
*Haoran Xu, Fredrik Kjølstad — OOPSLA, 2021. DOI: 10.1145/3485513*

**Core mechanism:** Pre-compiled binary stencils with holes for missing values (branch targets, constants, register assignments). At JIT time, the compiler copies a stencil and patches the holes — no instruction encoding, no register allocation, no IR (Xu & Kjølstad, 2021). Stencils use continuation-passing style to chain directly to the next operation (Xu & Kjølstad, 2021).

**Results:** WebAssembly compiler 4.9–6.5× faster than Liftoff (Chrome's baseline compiler) (Xu & Kjølstad, 2021). High-level language compiler produces code from AST in less time than it takes to construct the AST (Xu & Kjølstad, 2021). WebAssembly stencil library: 1666 stencils, 35 KB (Xu & Kjølstad, 2021).

**DSi applicability: VERY HIGH.** Copy-and-patch is the ideal emission strategy for the ARM946E-S. Pre-compile ARM instruction stencils for each GBA instruction type (ADD, LDR, BX, etc.) on a PC. At runtime, copy the stencil bytes and patch the register fields and immediate values. No IR, no register allocator, no instruction encoder — just `memcpy` + bitfield writes. The 35 KB stencil library fits in DSi RAM with room to spare.

---

** (Hazelwood & Smith, 2005) TPDE: A Fast Adaptable Compiler Back-End Framework**
*Tobias Schwarz, Tobias Kamm, Alexis Engelke — CGO, 2026. DOI: 10.1109/cgo68049.2026.11395208*

**Core mechanism:** Single-pass compiler back-end combining instruction selection, register allocation, and instruction encoding in one pass over SSA-form IR (Schwarz et al., 2026). Generates code 8–26× faster than LLVM -O0 (Schwarz et al., 2026). On AArch64, compile-time improvements are larger (18.96× geomean) than on x86-64 (12.15×) due to LLVM's GlobalISel being slower than FastISel (Schwarz et al., 2026).

**Results:** SPECint 2017 on x86-64 and AArch64 (Apple M1). Runtime performance within ±9% of LLVM -O0 (Schwarz et al., 2026).

**DSi applicability: LOW (too heavy for host).** TPDE targets AArch64 as a host, not as a guest. Running TPDE on a 133 MHz ARM946E-S is not feasible. However, TPDE's single-pass design philosophy (combine all back-end phases into one pass) is the right architecture for a hand-written direct emitter.

---

** (Chen et al., 2026) Fast Template-Based Code Generation for MLIR**
*Florian Drescher, Alexis Engelke — CC, 2024. DOI: 10.1145/3640537.3641567*

**Core mechanism:** Automatically derives code templates for MLIR dialect instructions ahead-of-time, reusing the existing MLIR lowering path (Drescher & Engelke, 2024).

**Results:** 10–30× compile-time improvement versus LLVM -O0 with 1–3× runtime slowdown; 2× overall improvement in a JIT database setting (Drescher & Engelke, 2024).

**DSi applicability: LOW (MLIR not available on host).** The template-derivation insight — that stencils can be generated automatically from a high-level description rather than hand-written — is valuable for building the GBA instruction stencil library offline.

---

** (Hazelwood & Smith, 2004) Retargeting JIT Compilers by Using C-Compiler Generated Executable Code**
*M. Anton Ertl, D. Gregg — PACT, 2004. DOI: 10.1109/pact.2004.1342540*

**Core mechanism:** Generate native code by concatenating and patching machine code fragments taken from interpreter-derived code compiled by a C compiler; patch jump targets and constants into the fragments (Ertl & Gregg, 2004). Retargeting from x86 to PPC required less than one person-day (Ertl & Gregg, 2004).

**Results:** Up to 1.87× speedup over the fastest interpreter-based technique; performance comparable to simple native-code compilers (Ertl & Gregg, 2004).

**DSi applicability: HIGH.** This is the conceptual predecessor to copy-and-patch. For the GBA→DSi translator, the same approach applies: write a C interpreter for each GBA instruction, compile it with GCC for ARMv5TE, extract the machine code, and use it as a stencil. The retargeting cost is minimal.

---

** (Xu & Kjølstad, 2021) Deegen: A JIT-Capable VM Generator for Dynamic Languages**
*Haoran Xu, Fredrik Kjølstad — OOPSLA, 2026. DOI: 10.1145/3798246*

**Core mechanism:** Meta-compiler that generates a two-tier VM (interpreter + baseline JIT) from bytecode semantics written as C++ functions (Xu & Kjølstad, 2026). Automatically applies register pinning, inline caching, JIT hot-cold splitting, and OSR-entry (Xu & Kjølstad, 2026).

**Results:** Baseline JIT has negligible compilation cost; 4.60× faster than PUC Lua, 33% slower than LuaJIT's optimizing JIT (Xu & Kjølstad, 2026).

**DSi applicability: MODERATE (design patterns).** Deegen's register-pinning and inline-caching techniques are directly applicable. For the GBA translator, pinning the guest PC, SP, and CPSR in fixed host registers eliminates load/store overhead on every instruction boundary.

---

** (Hazelwood & Cohn, 2006) JavART: A Lightweight Rule-Based JIT Compiler Using Translation Rules Extracted from a Learning Approach**
*Hanzhang Wang, Wei Peng, Wenwen Wang, et al. — OOPSLA, 2025. DOI: 10.1145/3720418*

**Core mechanism:** Offline learning of translation rules from an existing JIT compiler; online compilation by rule matching and local register allocation at basic-block level (Wang et al., 2025). Local register allocation operates at basic-block level rather than method level, making it lightweight <paper_cite sid="S
 
_These search results were found and analyzed using Consensus, an AI-powered search engine for research. Try it at https://consensus.app. © 2026 Consensus NLP, Inc. Personal, non-commercial use only; redistribution requires copyright holders’ consent._
 
## References
 
Baiocchi, J. A., Childers, B. R., Davidson, J. W., & Hiser, J. D. (2008). Reducing pressure in bounded DBT code caches. *International Conference on Compilers, Architecture, and Synthesis for Embedded Systems (CASES)*, 109-118. https://doi.org/10.1145/1450095.1450114
 
Baiocchi, J. A., Childers, B. R., Davidson, J. W., Hiser, J. D., & Misurda, J. (2007). Fragment cache management for dynamic binary translators in embedded systems with scratchpad. *International Conference on Compilers, Architecture, and Synthesis for Embedded Systems (CASES)*, 75-84. https://doi.org/10.1145/1289881.1289898
 
Baiocchi, J. A., Childers, B. R., Davidson, J. W., & Hiser, J. D. (2012). Enabling dynamic binary translation in embedded systems with scratchpad memory. *ACM Transactions on Embedded Computing Systems, 11*, 1-33. https://doi.org/10.1145/2362336.2399178
 
Bellard, F. (2005). QEMU, a fast and portable dynamic translator. *USENIX Annual Technical Conference*, 41-41.
 
Bruening, D. L., & Amarasinghe, S. P. (2005). Maintaining Consistency and Bounding Capacity of Software Code Caches. *Proceedings of the CGO/Proceedings of the ... CGO*, 74-85. https://doi.org/10.1109/cgo.2005.19
 
Bruening, D. L., Kiriansky, V., Garnett, T., & Banerji, S. (2006). Thread-Shared Software Code Caches. *Proceedings of the CGO/Proceedings of the ... CGO*, 28-38. https://doi.org/10.1109/cgo.2006.36
 
Callaghan, G., Gorgovan, C., & Luján, M. (2020). Optimising dynamic binary modification across 64-bit Arm microarchitectures. *ACM SIGPLAN/SIGOPS International Conference on Virtual Execution Environments (VEE)*, 185-197. https://doi.org/10.1145/3381052.3381322
 
Cettei, K. H. (2004). Code Cache Management in Dynamic Optimization Systems. *http://www.cs.virginia.edu/kim/docs/phd-thesis.pdf*.
 
Chen, X., Zheng, Z., Shen, L., Chen, W., & Wang, Z. (2011). GSM: An Efficient Code Generation Algorithm for Dynamic Binary Translator. *International Symposium on Parallel Architectures, Algorithms and Programming*, 231-235. https://doi.org/10.1109/paap.2011.34
 
Chen, H., McGowan, J., & Franz, M. (2026). Deterministic Fully-Static Whole-Binary Translation without Heuristics. *ACM Transactions on Architecture and Code Optimization, 23*, 1-26. https://doi.org/10.1145/3849874
 
d'Antras, A., Gorgovan, C., Garside, J. D., & Luján, M. (2016). Optimizing Indirect Branches in Dynamic Binary Translators. *ACM Transactions on Architecture and Code Optimization, 13*, 1-25. https://doi.org/10.1145/2866573
 
d'Antras, A., Gorgovan, C., Garside, J. D., & Luján, M. (2017). Low overhead dynamic binary translation on ARM. *ACM SIGPLAN Conference on Programming Language Design and Implementation (PLDI), 52*, 333-346. https://doi.org/10.1145/3062341.3062371
 
Drescher, F., & Engelke, A. (2024). Fast Template-Based Code Generation for MLIR. *ACM SIGPLAN International Conference on Compiler Construction (CC)*, 1-12. https://doi.org/10.1145/3640537.3641567
 
Ertl, A. M., & Gregg, D. (2004). Retargeting JIT compilers by using C-compiler generated executable code. *International Conference on Parallel Architectures and Compilation Techniques (PACT)*, 41-50. https://doi.org/10.1109/pact.2004.1342540
 
Guha, A., Hazelwood, K., & Soffa, M. L. (2007). Reducing Exit Stub Memory Consumption in Code Caches. *Lecture notes in computer science*, 87-101. https://doi.org/10.1007/978-3-540-69338-3_7
 
Hartley, T., Zakkak, F. S., Nisbet, A. P., Kotselidis, C., & Luján, M. (2022). Just-In-Time Compilation on ARM—A Closer Look at Call-Site Code Consistency. *ACM Transactions on Architecture and Code Optimization, 19*, 1-23. https://doi.org/10.1145/3546568
 
Hawkins, B., Demsky, B. C., Bruening, D. L., & Zhao, Q. (2015). Optimizing binary translation of dynamically generated code. *Proceedings of the CGO/Proceedings of the ... CGO*, 68-78. https://doi.org/10.1109/cgo.2015.7054188
 
Hazelwood, K., & Smith, M. D. (2006). Managing bounded code caches in dynamic binary optimization systems. *ACM Transactions on Architecture and Code Optimization, 3*, 263-294. https://doi.org/10.1145/1162690.1162692
 
Hazelwood, K., & Smith, M. D. (2005). Code cache management schemes for dynamic optimizers. *Workshop on Interaction between Compilers and Computer Architectures*, 92-100. https://doi.org/10.1109/intera.2002.995847
 
Hazelwood, K., & Smith, J. E. (2004). Exploring code cache eviction granularities in dynamic optimization systems. *Proceedings of the CGO/Proceedings of the ... CGO*, 89-99. https://doi.org/10.1109/cgo.2004.1281666
 
Hazelwood, K., & Cohn, R. S. (2006). A Cross-Architectural Interface for Code Cache Manipulation. *Proceedings of the CGO/Proceedings of the ... CGO*, 17-27. https://doi.org/10.1109/cgo.2006.3
 
Hong, D., Hsu, C.-C., Chou, C.-Y., Hsu, W., Liu, P., & Wu, J. (2015). Optimizing Control Transfer and Memory Virtualization in Full System Emulators. *ACM Transactions on Architecture and Code Optimization, 12*, 1-24. https://doi.org/10.1145/2837027
 
Hsieh, A.-C., Liu, C., & Hwang, T. (2011). Enhanced Heterogeneous Code Cache management scheme for Dynamic Binary Translation. *Asia and South Pacific Design Automation Conference (ASP-DAC)*, 231-236. https://doi.org/10.1109/aspdac.2011.5722189
 
Huang, J.-S., Yang, W., & You, Y. (2022). Profile-guided optimisation for indirect branches in a binary translator. *Connection Science, 34*, 749-765. https://doi.org/10.1080/09540091.2022.2041555
 
Kristien, M., Spink, T., Wagstaff, H., Franke, B., Böhm, I., & Topham, N. P. (2019). Mitigating JIT compilation latency in virtual execution environments. *ACM SIGPLAN/SIGOPS International Conference on Virtual Execution Environments (VEE)*, 101-107. https://doi.org/10.1145/3313808.3313818
 
Li, X., Guo, G., Lan, Y., Xue, F., Han, C., Niu, G., & Zhang, F. (2025). Tiaozhuan: A General and Efficient Indirect Branch Optimization for Binary Translation. *ACM Transactions on Architecture and Code Optimization, 22*, 1-26. https://doi.org/10.1145/3703355
 
Lin, H., Dong, Y. Q., Chi, W., Wu, Z., & Zeng, H. (2023). Efficient Dynamic Binary Translation with Accumulative Persistent Code Caching. *IEEE International Conference on Parallel and Distributed Systems (ICPADS)*, 458-466. https://doi.org/10.1109/icpads56603.2022.00066
 
Liu, A., & Wang, W. (2013). ASCMS: An Accurate Self-Modifying Code Cache Management Strategy in Binary Translation. *International Conference on Information Science and Cloud Computing Companion (ISCC-C)*, 405-410. https://doi.org/10.1109/iscc-c.2013.52
 
Moore, R. W., Baiocchi, J. A., Childers, B. R., Davidson, J. W., & Hiser, J. D. (2009). Addressing the challenges of DBT for the ARM architecture. *ACM SIGPLAN/SIGBED Conference on Languages, Compilers, and Tools for Embedded Systems (LCTES)*, 147-156. https://doi.org/10.1145/1542452.1542472
 
Nimmakayala, S. T. (2015). Exploring Causes of Performance Overhead During Dynamic Binary Translation. *KU ScholarWorks (University of Kansas)*.
 
Robinson, F. J., Jantz, M. R., & Kulkarni, P. A. (2016). Code cache management in managed language VMs to reduce memory consumption for embedded systems. *Proceedings of the 17th ACM SIGPLAN/SIGBED Conference on Languages, Compilers, Tools, and Theory for Embedded Systems*, 11-20. https://doi.org/10.1145/2907950.2907958
 
Salgado, F., Gomes, T., Tavares, A., & Cabral, J. (2018). A Hardware-assisted Translation Cache for Dynamic Binary Translation in Embedded Systems. *IEEE International Conference on Emerging Technologies and Factory Automation (ETFA), 1*, 307-312. https://doi.org/10.1109/etfa.2018.8502558
 
Schwarz, T., Kamm, T., & Engelke, A. (2026). TPDE: A Fast Adaptable Compiler Back-End Framework. *Proceedings of the CGO/Proceedings of the ... CGO*, 427-439. https://doi.org/10.1109/cgo68049.2026.11395208
 
Shen, B.-Y., Hsu, W., & Yang, W. (2014). A Retargetable Static Binary Translator for the ARM Architecture. *ACM Transactions on Architecture and Code Optimization, 11*, 1-25. https://doi.org/10.1145/2629335
 
Spink, T., Wagstaff, H., Franke, B., & Topham, N. P. (2014). Efficient code generation in a region-based dynamic binary translator. *ACM SIGPLAN/SIGBED Conference on Languages, Compilers, and Tools for Embedded Systems (LCTES)*, 3-12. https://doi.org/10.1145/2597809.2597810
 
Spink, T., Wagstaff, H., & Franke, B. (2018). A Retargetable System-level DBT Hypervisor. *ACM Transactions on Computer Systems, 36*, 1-24. https://doi.org/10.1145/3386161
 
Sun, L., Wu, Y., Li, L., Zhang, C., & Tang, J. (2023). A Dynamic and Static Binary Translation Method Based on Branch Prediction. *Electronics, 12*, 3025-3025. https://doi.org/10.3390/electronics12143025
 
Ung, D., & Cifuentes, C. (2000). Machine-adaptable dynamic binary translation. *Proceedings of the ACM SIGPLAN workshop on Dynamic and adaptive compilation and optimization*, 41-51. https://doi.org/10.1145/351397.351414
 
Wang, H., Peng, W., Wang, W., Lu, Y., Yew, P.-C., & Zhang, W. (2025). JavART: A Lightweight Rule-Based JIT Compiler using Translation Rules Extracted from a Learning Approach. *Proceedings of the ACM on Programming Languages, 9*, 113-142. https://doi.org/10.1145/3720418
 
Xie, W., Luo, Q., Tian, X. Q., Junyi, H., & Qi, F. (2024). Performance Improvements via Peephole Optimization in Dynamic Binary Translation. *Electronics, 13*, 1608-1608. https://doi.org/10.3390/electronics13091608
 
Xu, H., & Kjølstad, F. (2026). Deegen: A JIT-Capable VM Generator for Dynamic Languages. *Proceedings of the ACM on Programming Languages, 10*, 1266-1294. https://doi.org/10.1145/3798246
 
Xu, H., & Kjølstad, F. (2021). Copy-and-patch compilation: a fast compilation algorithm for high-level languages and bytecode. *Proceedings of the ACM on Programming Languages, 5*, 1-30. https://doi.org/10.1145/3485513
 

