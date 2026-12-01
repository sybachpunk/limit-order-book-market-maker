.PHONY: test test-cpp bench report data clean-data

# Python tests (includes the 1M-message fuzz test against the reference book)
test:
	uv run python -m pytest -q

# C++ tests (GoogleTest), Debug build
test-cpp:
	cmake --preset debug
	cmake --build --preset debug
	ctest --preset debug

# Benchmarks: Release build, JSON results, then reports/bench.md
bench:
	cmake --preset bench
	cmake --build --preset bench
	./build/bench/engine/bench/lob_bench --benchmark_repetitions=10 --benchmark_out=reports/bench.json --benchmark_out_format=json
	uv run python -m lobmm.benchreport

# Replay validation, strategies, figures, reports/summary.json and README.md
report:
	uv run python -m lobmm.report

# Regenerate the synthetic LOBSTER-format day used when data/lobster/ is empty
data: clean-data
	uv run python -c "from lobmm.synthetic import generate_day, write_lobster_files; write_lobster_files(generate_day(), 'data/synthetic')"

clean-data:
	rm -rf data/synthetic
