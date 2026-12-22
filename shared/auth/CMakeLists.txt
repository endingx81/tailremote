add_library(password_auth STATIC PasswordAuth.c PasswordPrompt.c
    argon2/src/argon2.c argon2/src/core.c argon2/src/encoding.c
    argon2/src/ref.c argon2/src/blake2/blake2b.c)
target_include_directories(password_auth PUBLIC . PRIVATE argon2/include)
target_compile_definitions(password_auth PRIVATE ARGON2_NO_THREADS)
set_target_properties(password_auth PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
if(WIN32)
    target_link_libraries(password_auth PUBLIC bcrypt)
else()
    target_link_libraries(password_auth PUBLIC pthread)
endif()
