import pybind11
from setuptools import Extension, setup

fixengine_ext = Extension(
    "fixengine._fixengine",
    sources=[
        "src/fixengine/message.cpp",
        "src/fixengine/session.cpp",
        "src/fixengine/bindings.cpp",
    ],
    include_dirs=[pybind11.get_include(), "src/fixengine"],
    language="c++",
    extra_compile_args=["-std=c++17", "-pthread"],
    extra_link_args=["-pthread"],
)

setup(
    cffi_modules=["src/string_utils/_build.py:ffibuilder"],
    ext_modules=[fixengine_ext],
    zip_safe=False,
)
