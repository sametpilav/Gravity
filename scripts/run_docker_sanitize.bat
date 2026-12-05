@echo off
setlocal enabledelayedexpansion

set "SCRIPT_DIR=%~dp0"
for %%I in ("%SCRIPT_DIR%..") do set "ROOT_DIR=%%~fI"

set "DOCKER_BUILDKIT=1"
echo [Gravity] Building sanitizer Docker image...
docker build -t gravity-sanitize:latest -f "%ROOT_DIR%\docker\Dockerfile.sanitize" "%ROOT_DIR%\docker"
if errorlevel 1 exit /b 1

echo [Gravity] Running ASan + UBSan build and CTest across 28 cores inside tmpfs /build...
docker run --rm --cpus=28 --tmpfs /build:rw,exec,size=4g -v "%ROOT_DIR%:/src:ro" gravity-sanitize:latest ^
    bash -lc "cmake -S /src -B /build -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug -DGRAVITY_ENABLE_SANITIZERS=ON -DGRAVITY_BUILD_TESTS=ON && cmake --build /build -j 28 && ctest --test-dir /build -j 28 --output-on-failure"
if errorlevel 1 exit /b 1

echo [Gravity] Running Clang libFuzzer + ASan + UBSan smoke suite across 28 cores inside tmpfs /build-fuzz...
docker run --rm --cpus=28 --tmpfs /build-fuzz:rw,exec,size=4g -v "%ROOT_DIR%:/src:ro" gravity-sanitize:latest ^
    bash -lc "cmake -S /src -B /build-fuzz -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug -DGRAVITY_ENABLE_SANITIZERS=ON -DGRAVITY_ENABLE_FUZZ=ON -DGRAVITY_BUILD_TESTS=OFF -DGRAVITY_BUILD_BENCHMARKS=OFF && cmake --build /build-fuzz -j 28 && /build-fuzz/gravity_fuzz_html_tokenizer -max_total_time=3 -rss_limit_mb=2048 && /build-fuzz/gravity_fuzz_html_tree -max_total_time=3 -rss_limit_mb=2048 && /build-fuzz/gravity_fuzz_url -max_total_time=3 -rss_limit_mb=2048 && /build-fuzz/gravity_fuzz_css -max_total_time=3 -rss_limit_mb=2048 && /build-fuzz/gravity_fuzz_net_csp_mime -max_total_time=3 -rss_limit_mb=2048"
if errorlevel 1 exit /b 1

echo [Gravity] Docker sanitizer and libFuzzer verification PASSED.
exit /b 0
