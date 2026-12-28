# cmake -DCOMMAND=<compiler and flags> -DSOURCE=<file> -P expect_error.cmake
#
# The misuse must be rejected, and the diagnostic must match the file's `// expect: <regex>` line.
# The same file with MPMC_CONTROL=1 has the mistake corrected and must compile, so that a broken
# include or an unrelated error cannot pass for the expected one.
file(STRINGS "${SOURCE}" expect REGEX "^// expect: " LIMIT_COUNT 1)
string(REPLACE "// expect: " "" expect "${expect}")
if(expect STREQUAL "")
  message(FATAL_ERROR "${SOURCE} has no '// expect: <regex>' line")
endif()

execute_process(COMMAND ${COMMAND} -DMPMC_CONTROL=true "${SOURCE}" RESULT_VARIABLE result
                ERROR_VARIABLE diagnostic)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "the corrected file must compile:\n${diagnostic}")
endif()

execute_process(COMMAND ${COMMAND} -DMPMC_CONTROL=false "${SOURCE}" RESULT_VARIABLE result
                ERROR_VARIABLE diagnostic)
if(result EQUAL 0)
  message(FATAL_ERROR "the misuse compiled")
endif()
if(NOT diagnostic MATCHES "${expect}")
  message(FATAL_ERROR "no '${expect}' in the diagnostic:\n${diagnostic}")
endif()
