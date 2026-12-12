LINUX_2.6 {
	global:
		__vdso_clock_gettime; __vdso_clock_getres; __vdso_gettimeofday; __vdso_time; __vdso_getcpu;
		clock_gettime; clock_getres; gettimeofday; time; getcpu; __shimx_vdso_tab;
	local: *;
};
