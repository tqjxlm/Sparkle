"""Cook-activity patterns of the app log, shared by every log gate."""


def count_runtime_cooks(lines):
    """Returns the number of on-the-fly cooks, each logged as a cook artifact
    miss. cooker_request fixtures cook at runtime by design and do not count. A
    relocated sky source (usd export) re-derives only its cheap fp16 master
    under the new name; every derived artifact must alias to packaged content
    by hash."""
    cooked = 0
    for line in lines:
        cooked += ("cook artifact miss, cooking " in line
                   and "cooking cooker_request_test" not in line
                   and not ("cooking skylight:" in line and "usd_export/" in line))
    return cooked
