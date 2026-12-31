# Neural Czech voice. tools/fetch-piper.sh (aarch64 only) downloads the prebuilt
# sherpa-onnx shared library, the Piper "Kasandra" model, its tokens and
# espeak-ng-data into third_party/piper. We link the prebuilt .so as-is and ship
# the data; the model is spoken at runtime from PIPER_DIR.
set(PIPER ${CMAKE_SOURCE_DIR}/third_party/piper)
file(GLOB PIPER_SO ${PIPER}/lib/*.so*)
if(NOT PIPER_SO)
    message(FATAL_ERROR "third_party/piper/lib has no .so — re-run tools/fetch-piper.sh")
endif()
