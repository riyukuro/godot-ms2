/**************************************************************************/
/*  compilation_pools_rd.h                                                */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include "core/object/worker_thread_pool.h"
#include "core/os/os.h"

// The threads shaders and pipelines are compiled on. They are not the shared pool's: a thread of the shared pool that waits
// runs other queued tasks meanwhile, so the rendering thread, waiting for the small tasks of a frame or for the next frame,
// could pick up a compilation and hold the frame for as long as it takes (tens of milliseconds for a shader, hundreds for a
// pipeline). Shaders and pipelines have a pool each, because a pipeline's task may wait for its shader. Half the processors:
// the rest stays with the frame.
struct CompilationPoolsRD {
	WorkerThreadPool *shaders = nullptr;
	WorkerThreadPool *pipelines = nullptr;

	static const CompilationPoolsRD &get() {
		static const CompilationPoolsRD pools; // Both at once: naming a pool is not safe on two threads.
		return pools;
	}

private:
	CompilationPoolsRD() {
#ifdef THREADS_ENABLED
		const int threads = MAX(2, OS::get_singleton()->get_default_thread_pool_size() / 2);
		shaders = WorkerThreadPool::get_named_pool(SNAME("ShaderCompilation"), threads);
		pipelines = WorkerThreadPool::get_named_pool(SNAME("PipelineCompilation"), threads);
#else
		shaders = WorkerThreadPool::get_singleton();
		pipelines = WorkerThreadPool::get_singleton();
#endif
	}
};
