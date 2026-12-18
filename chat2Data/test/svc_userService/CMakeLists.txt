# 共用真实服务连接、唯一测试记录及定向清理逻辑，避免各组测试重复配置。
add_library(chat2_data_test_support STATIC testSupport.cc)
target_link_libraries(chat2_data_test_support PUBLIC chat2Data::data GTest::gtest Threads::Threads)
target_include_directories(chat2_data_test_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

# 用户业务与 RPC 测试复用本机通知服务，不依赖正在运行的通知进程或真实邮箱。
add_library(chat2_data_user_notify_test_support STATIC notifyRpcTestServer.cc)
target_link_libraries(chat2_data_user_notify_test_support PUBLIC
    chat2Data::common chat2Data::proto bite_scaffold::bite_scaffold)
target_include_directories(chat2_data_user_notify_test_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory(userData)
add_subdirectory(sessionData)
add_subdirectory(codeData)

add_subdirectory(sessionManager)
add_subdirectory(userBusiness)
add_subdirectory(rpcImpl)
add_subdirectory(rpcServer)
