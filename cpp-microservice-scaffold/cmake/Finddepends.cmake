
# 查找一个必需的第三方库
macro(_bite_require_library key)
    find_library(BITE_${key}_LIBRARY
        NAMES ${ARGN}
        PATHS
            /usr/lib
            /usr/lib/x86_64-linux-gnu
            /usr/local/lib
            /usr/local/lib64
            /usr/lib64
    )

    if(NOT BITE_${key}_LIBRARY)
        message(FATAL_ERROR
            "Missing dependency: ${key} (searched: ${ARGN})"
        )
    endif()

    if(NOT TARGET bite_scaffold::dep_${key})
        add_library(bite_scaffold::dep_${key} INTERFACE IMPORTED)
        set_target_properties(
            bite_scaffold::dep_${key}
            PROPERTIES
            INTERFACE_LINK_LIBRARIES "${BITE_${key}_LIBRARY}"
        )
    endif()

    list(APPEND BITE_SCAFFOLD_DEP_TARGETS
        bite_scaffold::dep_${key}
    )

    message(STATUS "Found ${key}: ${BITE_${key}_LIBRARY}")
endmacro()

# 可选依赖：存在就加入，不存在则跳过
macro(_bite_optional_library key)
    find_library(BITE_${key}_LIBRARY NAMES ${ARGN})

    if(BITE_${key}_LIBRARY)
        if(NOT TARGET bite_scaffold::dep_${key})
            add_library(bite_scaffold::dep_${key} INTERFACE IMPORTED)
            set_target_properties(
                bite_scaffold::dep_${key}
                PROPERTIES
                INTERFACE_LINK_LIBRARIES "${BITE_${key}_LIBRARY}"
            )
        endif()

        list(APPEND BITE_SCAFFOLD_DEP_TARGETS
            bite_scaffold::dep_${key}
        )
    endif()
endmacro()

function(bite_scaffold_find_depends)
    set(BITE_SCAFFOLD_DEP_TARGETS "")

    # BRPC 相关
    _bite_require_library(brpc brpc)
    _bite_require_library(leveldb leveldb)
    _bite_require_library(protobuf protobuf)
    _bite_require_library(gflags gflags)
    _bite_require_library(ssl ssl)
    _bite_require_library(crypto crypto)

    # Etcd 相关
    _bite_require_library(cpr cpr)
    _bite_require_library(cpprest cpprest)
    _bite_require_library(etcd etcd-cpp-api)

    # FastDFS 相关
    _bite_require_library(fdfs fdfsclient)
    _bite_require_library(fastcommon fastcommon)

    # Redis 相关
    _bite_require_library(hiredis hiredis)
    _bite_require_library(redispp redis++)

    # 日志相关
    _bite_require_library(spdlog spdlog)
    _bite_require_library(fmt fmt)

    # 邮件相关
    _bite_require_library(curl curl)

    # ODB 相关：兼容当前安装的 2.5.0-b.27 版本
    _bite_require_library(odb odb-2.5.0-b.27 odb)
    _bite_require_library(odb_mysql
        odb-mysql-2.5.0-b.27 odb-mysql
    )

    # 根据实际使用情况附加的依赖
    _bite_optional_library(odb_boost
        odb-boost-2.5.0-b.27 odb-boost
    )
    _bite_optional_library(ev ev)
    _bite_optional_library(boost_system boost_system)

    set(BITE_SCAFFOLD_DEP_TARGETS
        "${BITE_SCAFFOLD_DEP_TARGETS}"
        PARENT_SCOPE
    )
endfunction()
