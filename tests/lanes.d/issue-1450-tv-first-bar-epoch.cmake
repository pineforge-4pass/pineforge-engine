# TradingView's first computed bar before 1970: a public script suite on invented records.
add_test(NAME test_tv_first_bar_epoch
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tests/test_tv_first_bar_epoch.py)
