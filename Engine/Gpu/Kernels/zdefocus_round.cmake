slang_add_kernel(zdefocus_round_fast Kernels/zdefocus_round.slang ENTRY zdefocus_round_fast REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(zdefocus_round_fast_f64 Kernels/zdefocus_round.slang ENTRY zdefocus_round_fast REGISTRY NatronGpu FLAGS -fp-mode precise -DZDEFOCUS_ROUND_FLOAT64)
slang_add_kernel(zdefocus_round_accurate Kernels/zdefocus_round.slang ENTRY zdefocus_round_accurate REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(zdefocus_round_accurate_f64 Kernels/zdefocus_round.slang ENTRY zdefocus_round_accurate REGISTRY NatronGpu FLAGS -fp-mode precise -DZDEFOCUS_ROUND_FLOAT64)
