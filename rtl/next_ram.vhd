-- NEXTMegaCD: the block RAMs MiSTer's MegaCD core asks for (rtl/bram.vhd
-- there is Altera's altsyncram), written so Vivado infers Xilinx block or
-- distributed RAM.  Same entity names, generics and ports.
--
--   spram, spram_sz    single port, read-during-write new data
--   dpram, DualPortRAM true dual port, same widths
--   dpram_dif          true dual port, port widths may differ (a power of
--                      two apart); the narrow side's low address bits pick
--                      the part of the wide word (low part first), as
--                      altsyncram's mixed-width mode does
--   obj_cache          the VDP's sprite cache: 128 x 32, byte write enables
--
-- (VHDL-93: Vivado reads this file without -vhdl2008, for the shared
-- variables of the true dual-port RAMs)
--
-- GPL-3.0

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity spram_sz is
	generic (
		addr_width    : integer := 8;
		data_width    : integer := 8;
		numwords      : integer := 2**8;
		mem_init_file : string := " ";
		mem_name      : string := "MEM"
	);
	port (
		clock   : in  std_logic;
		address : in  std_logic_vector(addr_width-1 downto 0);
		data    : in  std_logic_vector(data_width-1 downto 0) := (others => '0');
		enable  : in  std_logic := '1';
		wren    : in  std_logic := '0';
		q       : out std_logic_vector(data_width-1 downto 0);
		cs      : in  std_logic := '1'
	);
end entity;

architecture rtl of spram_sz is
	type mem_t is array(0 to numwords-1) of std_logic_vector(data_width-1 downto 0);
	signal mem : mem_t := (others => (others => '0'));
	signal q0  : std_logic_vector(data_width-1 downto 0) := (others => '0');
begin
	process(clock)
		variable a : integer range 0 to 2**addr_width-1;
	begin
		if rising_edge(clock) then
			if enable = '1' then
				a := to_integer(unsigned(address));
				if a < numwords then
					if wren = '1' and cs = '1' then
						mem(a) <= data;
						q0 <= data;
					else
						q0 <= mem(a);
					end if;
				end if;
			end if;
		end if;
	end process;
	q <= q0 when cs = '1' else (others => '1');
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity spram is
	generic (
		addr_width    : integer := 8;
		data_width    : integer := 8;
		mem_init_file : string := " ";
		mem_name      : string := "MEM"
	);
	port (
		clock   : in  std_logic;
		address : in  std_logic_vector(addr_width-1 downto 0);
		data    : in  std_logic_vector(data_width-1 downto 0) := (others => '0');
		enable  : in  std_logic := '1';
		wren    : in  std_logic := '0';
		q       : out std_logic_vector(data_width-1 downto 0);
		cs      : in  std_logic := '1'
	);
end entity;

architecture rtl of spram is
begin
	ram : entity work.spram_sz
	generic map(addr_width, data_width, 2**addr_width, mem_init_file, mem_name)
	port map(clock, address, data, enable, wren, q, cs);
end architecture;

-- ------------------------------------------------------------------ dpram_dif
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity dpram_dif is
	generic (
		addr_width_a  : integer := 8;
		data_width_a  : integer := 8;
		addr_width_b  : integer := 8;
		data_width_b  : integer := 8;
		mem_init_file : string := " "
	);
	port (
		clock     : in  std_logic;

		address_a : in  std_logic_vector(addr_width_a-1 downto 0);
		data_a    : in  std_logic_vector(data_width_a-1 downto 0) := (others => '0');
		enable_a  : in  std_logic := '1';
		wren_a    : in  std_logic := '0';
		q_a       : out std_logic_vector(data_width_a-1 downto 0);
		cs_a      : in  std_logic := '1';

		address_b : in  std_logic_vector(addr_width_b-1 downto 0) := (others => '0');
		data_b    : in  std_logic_vector(data_width_b-1 downto 0) := (others => '0');
		enable_b  : in  std_logic := '1';
		wren_b    : in  std_logic := '0';
		q_b       : out std_logic_vector(data_width_b-1 downto 0);
		cs_b      : in  std_logic := '1'
	);
end entity;

architecture rtl of dpram_dif is
	-- the narrow width, and how many narrow words make a wide one
	function imin(a, b : integer) return integer is begin if a < b then return a; else return b; end if; end function;
	function imax(a, b : integer) return integer is begin if a > b then return a; else return b; end if; end function;
	constant NW    : integer := imin(data_width_a, data_width_b);
	constant RATIO : integer := imax(data_width_a, data_width_b) / NW;
	constant AW    : integer := imin(addr_width_a, addr_width_b);   -- the wide side's address bits
	constant SEL_W : integer := imax(addr_width_a, addr_width_b) - AW;

	signal q0 : std_logic_vector(data_width_a-1 downto 0);
	signal q1 : std_logic_vector(data_width_b-1 downto 0);
begin
	q_a <= q0 when cs_a = '1' else (others => '1');
	q_b <= q1 when cs_b = '1' else (others => '1');

	same : if RATIO = 1 generate
		type mem_t is array(0 to 2**addr_width_a-1) of std_logic_vector(data_width_a-1 downto 0);
		shared variable mem : mem_t := (others => (others => '0'));
	begin
		process(clock) begin
			if rising_edge(clock) then
				if enable_a = '1' then
					if wren_a = '1' and cs_a = '1' then
						mem(to_integer(unsigned(address_a))) := data_a;
					end if;
					q0 <= mem(to_integer(unsigned(address_a)));
				end if;
			end if;
		end process;
		process(clock) begin
			if rising_edge(clock) then
				if enable_b = '1' then
					if wren_b = '1' and cs_b = '1' then
						mem(to_integer(unsigned(address_b))) := data_b;
					end if;
					q1 <= mem(to_integer(unsigned(address_b)));
				end if;
			end if;
		end process;
	end generate;

	-- different widths: RATIO memories of the narrow width side by side; the
	-- wide port uses all of them at once, the narrow one the one its low
	-- address bits pick
	mixed : if RATIO > 1 generate
		signal na_sel_q : std_logic_vector(SEL_W-1 downto 0) := (others => '0');
		type nq_t is array(0 to RATIO-1) of std_logic_vector(NW-1 downto 0);
		signal nq_a, nq_b : nq_t;
	begin
		parts : for i in 0 to RATIO-1 generate
			type mem_t is array(0 to 2**AW-1) of std_logic_vector(NW-1 downto 0);
			shared variable mem : mem_t := (others => (others => '0'));
			signal wa, wb : std_logic;
			signal aa, ab : integer range 0 to 2**AW-1;
			signal da, db : std_logic_vector(NW-1 downto 0);
		begin
			a_narrow : if data_width_a < data_width_b generate
				aa <= to_integer(unsigned(address_a(addr_width_a-1 downto SEL_W)));
				wa <= '1' when wren_a = '1' and cs_a = '1' and to_integer(unsigned(address_a(SEL_W-1 downto 0))) = i else '0';
				da <= data_a(NW-1 downto 0);
				ab <= to_integer(unsigned(address_b));
				wb <= wren_b and cs_b;
				db <= data_b((i+1)*NW-1 downto i*NW);
			end generate;
			b_narrow : if data_width_a > data_width_b generate
				ab <= to_integer(unsigned(address_b(addr_width_b-1 downto SEL_W)));
				wb <= '1' when wren_b = '1' and cs_b = '1' and to_integer(unsigned(address_b(SEL_W-1 downto 0))) = i else '0';
				db <= data_b(NW-1 downto 0);
				aa <= to_integer(unsigned(address_a));
				wa <= wren_a and cs_a;
				da <= data_a((i+1)*NW-1 downto i*NW);
			end generate;

			process(clock) begin
				if rising_edge(clock) then
					if enable_a = '1' then
						if wa = '1' then mem(aa) := da; end if;
						nq_a(i) <= mem(aa);
					end if;
				end if;
			end process;
			process(clock) begin
				if rising_edge(clock) then
					if enable_b = '1' then
						if wb = '1' then mem(ab) := db; end if;
						nq_b(i) <= mem(ab);
					end if;
				end if;
			end process;
		end generate;

		a_is_narrow : if data_width_a < data_width_b generate
			process(clock) begin
				if rising_edge(clock) then
					if enable_a = '1' then na_sel_q <= address_a(SEL_W-1 downto 0); end if;
				end if;
			end process;
			q0 <= nq_a(to_integer(unsigned(na_sel_q)));
			wide_b : for i in 0 to RATIO-1 generate
				q1((i+1)*NW-1 downto i*NW) <= nq_b(i);
			end generate;
		end generate;
		b_is_narrow : if data_width_a > data_width_b generate
			process(clock) begin
				if rising_edge(clock) then
					if enable_b = '1' then na_sel_q <= address_b(SEL_W-1 downto 0); end if;
				end if;
			end process;
			q1 <= nq_b(to_integer(unsigned(na_sel_q)));
			wide_a : for i in 0 to RATIO-1 generate
				q0((i+1)*NW-1 downto i*NW) <= nq_a(i);
			end generate;
		end generate;
	end generate;
end architecture;

-- ------------------------------------------------------------------ dpram
library ieee;
use ieee.std_logic_1164.all;

entity dpram is
	generic (
		addr_width    : integer := 8;
		data_width    : integer := 8;
		mem_init_file : string := " "
	);
	port (
		clock     : in  std_logic;
		address_a : in  std_logic_vector(addr_width-1 downto 0);
		data_a    : in  std_logic_vector(data_width-1 downto 0) := (others => '0');
		enable_a  : in  std_logic := '1';
		wren_a    : in  std_logic := '0';
		q_a       : out std_logic_vector(data_width-1 downto 0);
		cs_a      : in  std_logic := '1';
		address_b : in  std_logic_vector(addr_width-1 downto 0) := (others => '0');
		data_b    : in  std_logic_vector(data_width-1 downto 0) := (others => '0');
		enable_b  : in  std_logic := '1';
		wren_b    : in  std_logic := '0';
		q_b       : out std_logic_vector(data_width-1 downto 0);
		cs_b      : in  std_logic := '1'
	);
end entity;

architecture rtl of dpram is
begin
	ram : entity work.dpram_dif
	generic map(addr_width, data_width, addr_width, data_width, mem_init_file)
	port map(clock, address_a, data_a, enable_a, wren_a, q_a, cs_a, address_b, data_b, enable_b, wren_b, q_b, cs_b);
end architecture;

-- ------------------------------------------------------------------ DualPortRAM
library ieee;
use ieee.std_logic_1164.all;

entity DualPortRAM is
	generic (
		addrbits : integer := 8;
		databits : integer := 8
	);
	port (
		clock     : in  std_logic;
		address_a : in  std_logic_vector(addrbits-1 downto 0);
		data_a    : in  std_logic_vector(databits-1 downto 0) := (others => '0');
		wren_a    : in  std_logic := '0';
		q_a       : out std_logic_vector(databits-1 downto 0);
		address_b : in  std_logic_vector(addrbits-1 downto 0) := (others => '0');
		data_b    : in  std_logic_vector(databits-1 downto 0) := (others => '0');
		wren_b    : in  std_logic := '0';
		q_b       : out std_logic_vector(databits-1 downto 0)
	);
end entity;

architecture rtl of DualPortRAM is
begin
	ram : entity work.dpram_dif
	generic map(addrbits, databits, addrbits, databits)
	port map(clock, address_a, data_a, '1', wren_a, q_a, '1', address_b, data_b, '1', wren_b, q_b, '1');
end architecture;

-- ------------------------------------------------------------------ obj_cache
library ieee;
use ieee.std_logic_1164.all;

entity obj_cache is
	port (
		byteena_a : in  std_logic_vector(3 downto 0) := (others => '1');
		clock     : in  std_logic := '1';
		data      : in  std_logic_vector(31 downto 0);
		rdaddress : in  std_logic_vector(6 downto 0);
		wraddress : in  std_logic_vector(6 downto 0);
		wren      : in  std_logic := '0';
		q         : out std_logic_vector(31 downto 0)
	);
end entity;

architecture rtl of obj_cache is
	constant zero8 : std_logic_vector(7 downto 0) := (others => '0');
begin
	bytes : for i in 0 to 3 generate
		signal we : std_logic;
	begin
		we <= wren and byteena_a(i);
		ram : entity work.dpram_dif
		generic map(7, 8, 7, 8)
		port map(clock, rdaddress, zero8, '1', '0', q(8*i+7 downto 8*i), '1',
		         wraddress, data(8*i+7 downto 8*i), '1', we, open, '1');
	end generate;
end architecture;
