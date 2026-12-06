#include "optimizer.hpp"
#include "constant_folder.hpp"
#include "constant_propagator.hpp"
#include "dead_code_eliminator.hpp"
#include "method_inliner.hpp"
#include "deterministic_loop_optimizer.hpp"
#include "loop_unroller.hpp"
#include "loop_parallelizer.hpp"

void Optimizer::optimize(std::vector<std::unique_ptr<Stmt>> &program, bool enableLoopParallelization)
{
    ConstantFolder().run(program);
    ConstantPropagator().run(program);
    ConstantFolder().run(program);
    DeadCodeEliminator(retainClasses).run(program);

    MethodInliner().run(program);

    ConstantFolder().run(program);
    ConstantPropagator().run(program);
    ConstantFolder().run(program);
    DeadCodeEliminator(retainClasses).run(program);

    DeterministicLoopOptimizer().run(program);
    ConstantFolder().run(program);
    ConstantPropagator().run(program);
    ConstantFolder().run(program);
    DeadCodeEliminator(retainClasses).run(program);

    LoopUnroller().run(program);
    DeadCodeEliminator(retainClasses).run(program);

    if (enableLoopParallelization)
        LoopParallelizer().run(program);
}
