pybind11_add_module(pylob pylob.cpp)
target_link_libraries(pylob PRIVATE lob)

# Installed into the lobmm package by scikit-build-core (`uv sync`). The
# editable install maps lobmm.pylob to that installed copy, so nothing is
# written into the source tree.
install(TARGETS pylob LIBRARY DESTINATION lobmm RUNTIME DESTINATION lobmm)
